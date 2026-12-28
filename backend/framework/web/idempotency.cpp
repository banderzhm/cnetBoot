module cnetboot.framework.web.idempotency;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.crypto;
import cnetboot.framework.error;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;

namespace cnetboot::framework::web {
namespace {

[[nodiscard]] auto valid_idempotency_key(std::string_view key, std::size_t max_len) noexcept -> bool
{
    if (key.empty() || key.size() > max_len)
        return false;
    return std::ranges::all_of(key, [](unsigned char ch)
    {
        return ch >= 0x21U && ch <= 0x7EU;
    });
}

} // namespace

auto in_memory_idempotency_store::claim(
    std::string_view key, std::chrono::seconds in_progress_ttl)
    -> cnetmod::task<std::expected<idempotency_claim_result, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    const auto k = std::string{key};
    if (const auto it = records_.find(k); it != records_.end())
    {
        if (it->second.expires_at > now)
        {
            if (it->second.completed)
                co_return idempotency_claim_result{
                    .state = idempotency_claim_state::completed,
                    .replay = it->second.response,
                };
            co_return idempotency_claim_result{
                .state = idempotency_claim_state::in_progress,
            };
        }
        records_.erase(it);
    }
    records_.emplace(k, record{
        .completed = false,
        .expires_at = now + in_progress_ttl,
    });
    co_return idempotency_claim_result{.state = idempotency_claim_state::acquired};
}

auto in_memory_idempotency_store::complete(
    std::string_view key,
    const cached_idempotent_response& response,
    std::chrono::seconds completed_ttl)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    records_[std::string{key}] = record{
        .completed = true,
        .response = response,
        .expires_at = now + completed_ttl,
    };
    co_return {};
}

auto in_memory_idempotency_store::abandon(std::string_view key)
    -> cnetmod::task<void>
{
    std::scoped_lock guard{mutex_};
    records_.erase(std::string{key});
    co_return;
}

auto with_idempotency(
    cnetmod::http::endpoint_metadata metadata,
    std::int64_t ttl_seconds,
    bool required) -> cnetmod::http::endpoint_metadata
{
    metadata.add(idempotent_policy{.ttl_seconds = ttl_seconds, .required = required});
    return metadata;
}

auto with_repeat_submit(
    cnetmod::http::endpoint_metadata metadata,
    std::int64_t window_seconds) -> cnetmod::http::endpoint_metadata
{
    metadata.add(repeat_submit_policy{
        .window_seconds = window_seconds > 0 ? window_seconds : 5});
    return metadata;
}

auto idempotency_middleware(
    std::shared_ptr<idempotency_store> store,
    idempotency_options options) -> cnetmod::http::middleware_fn
{
    return [store = std::move(store), opts = std::move(options)](
               cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        if (!opts.enabled || !store)
        {
            co_await next();
            co_return;
        }
        const auto* endpoint = request.endpoint();
        const auto* policy = endpoint == nullptr
            ? nullptr
            : endpoint->metadata.find<idempotent_policy>();
        const auto* repeat_policy = endpoint == nullptr
            ? nullptr
            : endpoint->metadata.find<repeat_submit_policy>();
        if (policy == nullptr && repeat_policy == nullptr)
        {
            co_await next();
            co_return;
        }

        const auto tenant = cnetboot::framework::tenant::current_tenant(request);
        const auto auth_header = request.get_header("Authorization");
        const auto api_key_header = request.get_header("X-API-Key");
        std::string actor_hash;
        if (!auth_header.empty())
        {
            actor_hash = cnetboot::framework::crypto::sha256_hex(auth_header).substr(0, 16);
        }
        else if (!api_key_header.empty())
        {
            actor_hash = cnetboot::framework::crypto::sha256_hex(api_key_header).substr(0, 16);
        }
        else
        {
            // Anonymous callers (e.g. login / public forms): isolate by client IP + User-Agent
            // so rapid double-clicks from one user never block another anonymous user.
            const auto ip = cnetmod::http::resolve_client_ip(request, opts.trusted_proxies);
            const auto ua = request.get_header("User-Agent");
            actor_hash = cnetboot::framework::crypto::sha256_hex(
                std::format("{}|{}", ip, ua)).substr(0, 16);
        }

        const auto raw_key = request.get_header(opts.header_name);

        // Mode A: Automatic payload-fingerprint anti-repeat-submit (no client key required)
        if (raw_key.empty() && repeat_policy != nullptr &&
            (policy == nullptr || !policy->required))
        {
            const auto body = co_await request.read_full_body();
            const auto fp = cnetboot::framework::crypto::sha256_hex(body);
            const auto scope_key = std::format("cnetboot:repeat:{}:{}:{}:{}:{}",
                tenant.empty() ? "default" : tenant, actor_hash,
                request.method(), request.path(), fp);

            const auto window = std::chrono::seconds{
                repeat_policy->window_seconds > 0 ? repeat_policy->window_seconds : 5};
            const auto claimed = co_await store->claim(scope_key, window);
            if (!claimed)
            {
                respond_error(request,
                    cnetboot::framework::error::error_code::upstream_unavailable);
                co_return;
            }
            if (claimed->state != idempotency_claim_state::acquired)
            {
                respond_error(request,
                    cnetboot::framework::error::error_code::request_idempotency_conflict,
                    "Duplicate submission detected; please wait before retrying");
                co_return;
            }

            std::exception_ptr captured;
            try
            {
                co_await next();
            }
            catch (...)
            {
                captured = std::current_exception();
            }
            if (captured)
            {
                co_await store->abandon(scope_key);
                std::rethrow_exception(captured);
            }
            if (request.resp().status_code() >= 500)
                co_await store->abandon(scope_key);
            co_return;
        }

        // Mode B: Explicit Idempotency-Key (conflict on concurrent in-flight, replay on completed)
        if (policy == nullptr)
        {
            co_await next();
            co_return;
        }
        if (raw_key.empty())
        {
            if (policy->required)
            {
                respond_error(request,
                    cnetboot::framework::error::error_code::request_invalid_argument,
                    "Idempotency-Key header is required");
                co_return;
            }
            co_await next();
            co_return;
        }

        if (!valid_idempotency_key(raw_key, opts.max_key_length))
        {
            respond_error(request,
                cnetboot::framework::error::error_code::request_invalid_argument,
                "Invalid Idempotency-Key header");
            co_return;
        }

        const auto scope_key = std::format("cnetboot:idem:{}:{}:{}:{}:{}",
            tenant.empty() ? "default" : tenant, actor_hash,
            request.method(), request.path(), raw_key);

        const auto claimed = co_await store->claim(
            scope_key, std::chrono::seconds{opts.in_progress_ttl_seconds});
        if (!claimed)
        {
            respond_error(request,
                cnetboot::framework::error::error_code::upstream_unavailable);
            co_return;
        }

        if (claimed->state == idempotency_claim_state::in_progress)
        {
            respond_error(request,
                cnetboot::framework::error::error_code::request_idempotency_conflict);
            co_return;
        }

        if (claimed->state == idempotency_claim_state::completed && claimed->replay)
        {
            request.resp()
                .set_status(claimed->replay->status_code)
                .set_header("Content-Type", claimed->replay->content_type)
                .set_header("X-Idempotent-Replayed", "true")
                .set_body(claimed->replay->body);
            co_return;
        }

        std::exception_ptr captured;
        try
        {
            co_await next();
        }
        catch (...)
        {
            captured = std::current_exception();
        }
        if (captured)
        {
            co_await store->abandon(scope_key);
            std::rethrow_exception(captured);
        }

        const int status = request.resp().status_code();
        if (status >= 500)
        {
            co_await store->abandon(scope_key);
            co_return;
        }

        const auto ct = request.resp().get_header("Content-Type");
        const cached_idempotent_response cached{
            .status_code = status,
            .content_type = ct.empty() ? std::string{"application/json"} : std::string{ct},
            .body = std::string{request.resp().body()},
        };
        const auto ttl = policy->ttl_seconds > 0
            ? policy->ttl_seconds
            : opts.completed_ttl_seconds;
        (void)co_await store->complete(scope_key, cached, std::chrono::seconds{ttl});
        request.resp().set_header("X-Idempotent-Replayed", "false");
    };
}

} // namespace cnetboot::framework::web
