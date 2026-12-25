module cnetboot.framework.web.idempotency;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.redis;
import cnetboot.framework.crypto;
import cnetboot.framework.error;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;

namespace cnetboot::framework::web {
namespace {

constexpr std::string_view in_progress_marker{"IN_PROGRESS"};
constexpr std::string_view completed_prefix{"DONE|"};

constexpr std::string_view claim_script =
    "if redis.call('SET',KEYS[1],ARGV[1],'NX','EX',ARGV[2]) then return 1 else return 0 end";

[[nodiscard]] auto encode_completed(const cached_idempotent_response& resp) -> std::string
{
    return std::format("{}{}|{}|{}",
        completed_prefix, resp.status_code, resp.content_type.size(), resp.content_type) +
        resp.body;
}

[[nodiscard]] auto decode_completed(std::string_view raw)
    -> std::optional<cached_idempotent_response>
{
    if (!raw.starts_with(completed_prefix))
        return std::nullopt;
    raw.remove_prefix(completed_prefix.size());
    const auto sep1 = raw.find('|');
    if (sep1 == std::string_view::npos)
        return std::nullopt;
    int status_code{};
    const auto status_sv = raw.substr(0U, sep1);
    const auto [p1, ec1] = std::from_chars(
        status_sv.data(), status_sv.data() + status_sv.size(), status_code);
    if (ec1 != std::errc{} || p1 != status_sv.data() + status_sv.size())
        return std::nullopt;
    raw.remove_prefix(sep1 + 1U);

    const auto sep2 = raw.find('|');
    if (sep2 == std::string_view::npos)
        return std::nullopt;
    std::size_t ct_len{};
    const auto len_sv = raw.substr(0U, sep2);
    const auto [p2, ec2] = std::from_chars(
        len_sv.data(), len_sv.data() + len_sv.size(), ct_len);
    if (ec2 != std::errc{} || p2 != len_sv.data() + len_sv.size())
        return std::nullopt;
    raw.remove_prefix(sep2 + 1U);
    if (ct_len > raw.size())
        return std::nullopt;
    return cached_idempotent_response{
        .status_code = status_code,
        .content_type = std::string{raw.substr(0U, ct_len)},
        .body = std::string{raw.substr(ct_len)},
    };
}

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

redis_idempotency_store::redis_idempotency_store(
    cnetmod::redis::redis_template& redis) noexcept
    : redis_{&redis}
{
}

auto redis_idempotency_store::claim(
    std::string_view key, std::chrono::seconds in_progress_ttl)
    -> cnetmod::task<std::expected<idempotency_claim_result, std::string>>
{
    const auto ttl_s = std::to_string(std::max<std::int64_t>(1, in_progress_ttl.count()));
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 2> args{std::string{in_progress_marker}, ttl_s};
    const auto acquired = co_await redis_->eval_integer(claim_script, keys, args);
    if (!acquired)
        co_return std::unexpected{acquired.error().message()};
    if (*acquired == 1)
        co_return idempotency_claim_result{.state = idempotency_claim_state::acquired};

    const auto existing = co_await redis_->get(key);
    if (!existing)
        co_return std::unexpected{existing.error().message()};
    if (!existing->has_value() || **existing == in_progress_marker)
        co_return idempotency_claim_result{.state = idempotency_claim_state::in_progress};
    auto decoded = decode_completed(**existing);
    if (!decoded)
        co_return idempotency_claim_result{.state = idempotency_claim_state::in_progress};
    co_return idempotency_claim_result{
        .state = idempotency_claim_state::completed,
        .replay = std::move(*decoded),
    };
}

auto redis_idempotency_store::complete(
    std::string_view key,
    const cached_idempotent_response& response,
    std::chrono::seconds completed_ttl)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto encoded = encode_completed(response);
    const auto saved = co_await redis_->set(
        key, encoded, cnetmod::redis::ttl_seconds{completed_ttl});
    if (!saved)
        co_return std::unexpected{saved.error().message()};
    co_return {};
}

auto redis_idempotency_store::abandon(std::string_view key)
    -> cnetmod::task<void>
{
    (void)co_await redis_->del(key);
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
