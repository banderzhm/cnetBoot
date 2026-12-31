module cnetboot.framework.web.idempotency;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.spawn;
import cnetmod.coro.cancel;
import cnetmod.executor.async_op;
import cnetmod.io.io_context;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.crypto;
import cnetboot.framework.error;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.wire;

namespace cnetboot::framework::web {
namespace {

constexpr std::string_view unresolved = "internal/commit-unknown";

// Stop the renewal timer on every exit, including exceptions. The coroutine
// owns its strings and never references the request after it has unwound.
struct renewal
{
    std::shared_ptr<cnetmod::cancel_token> stop;
    renewal(
        const std::shared_ptr<idempotency_store>& store,
        std::string_view key,
        std::string_view owner,
        std::chrono::seconds ttl)
    {
        auto* io = cnetmod::io_context::current();
        if (!io || ttl.count() <= 0)
            return;
        stop = std::make_shared<cnetmod::cancel_token>();
        cnetmod::spawn(*io, run(io, store, std::string{key}, std::string{owner}, ttl, stop));
    }
    renewal(const renewal&) = delete;
    auto operator=(const renewal&) -> renewal& = delete;
    ~renewal()
    {
        if (stop)
            stop->cancel();
    }
    static auto run(
        cnetmod::io_context* io,
        std::shared_ptr<idempotency_store> store,
        std::string key,
        std::string owner,
        std::chrono::seconds ttl,
        std::shared_ptr<cnetmod::cancel_token> token) -> cnetmod::task<void>
    {
        const auto period = std::chrono::duration_cast<std::chrono::milliseconds>(ttl) / 3;
        while (!token->is_cancelled())
        {
            if (!(co_await cnetmod::async_timer_wait(*io, period, *token)) || token->is_cancelled())
                co_return;
            if (!(co_await store->renew(key, owner, ttl)))
                co_return;
        }
    }
};
auto fence_unknown(idempotency_store& store, std::string_view key, std::string_view owner)
    -> cnetmod::task<void>
{
    const cached_idempotent_response marker{.status_code = 500, .content_type = std::string{unresolved}};
    (void)co_await store.complete(key, owner, marker, std::chrono::seconds::zero());
}

[[nodiscard]] auto valid_idempotency_key(std::string_view key, std::size_t max_len) noexcept -> bool
{
    if (key.empty() || key.size() > max_len)
        return false;
    return std::ranges::all_of(key, [](unsigned char ch) { return ch >= 0x21U && ch <= 0x7EU; });
}

} // namespace

auto in_memory_idempotency_store::claim(std::string_view key, std::chrono::seconds in_progress_ttl)
    -> cnetmod::task<std::expected<idempotency_claim_result, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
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
    static std::atomic_uint64_t next{};
    auto owner = std::to_string(++next);
    records_.emplace(
        k,
        record{
            .owner = owner,
            .completed = false,
            .expires_at = now + in_progress_ttl,
        });
    co_return idempotency_claim_result{
        .state = idempotency_claim_state::acquired,
        .owner = std::move(owner)
    };
}

auto in_memory_idempotency_store::complete(
    std::string_view key,
    std::string_view owner,
    const cached_idempotent_response& response,
    std::chrono::seconds completed_ttl) -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = records_.find(std::string{key});
    if (it == records_.end() || it->second.completed || it->second.owner != owner ||
        it->second.expires_at <= now)
        co_return std::unexpected{std::string{"idempotency lease lost"}};
    it->second = record{
        .completed = true,
        .response = response,
        .expires_at = response.content_type == unresolved ? std::chrono::steady_clock::time_point::max()
                                                          : now + completed_ttl,
    };
    co_return {};
}

auto in_memory_idempotency_store::renew(
    std::string_view key,
    std::string_view owner,
    std::chrono::seconds ttl) -> cnetmod::task<bool>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = records_.find(std::string{key});
    const auto now = std::chrono::steady_clock::now();
    if (it == records_.end() || it->second.completed || it->second.owner != owner ||
        it->second.expires_at <= now)
        co_return false;
    it->second.expires_at = now + ttl;
    co_return true;
}

auto in_memory_idempotency_store::abandon(std::string_view key, std::string_view owner)
    -> cnetmod::task<void>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = records_.find(std::string{key});
    if (it != records_.end() && !it->second.completed && it->second.owner == owner)
        records_.erase(it);
    co_return;
}

auto with_idempotency(cnetmod::http::endpoint_metadata metadata, std::int64_t ttl_seconds, bool required)
    -> cnetmod::http::endpoint_metadata
{
    metadata.add(idempotent_policy{.ttl_seconds = ttl_seconds, .required = required});
    return metadata;
}

auto with_repeat_submit(cnetmod::http::endpoint_metadata metadata, std::int64_t window_seconds)
    -> cnetmod::http::endpoint_metadata
{
    metadata.add(repeat_submit_policy{.window_seconds = window_seconds > 0 ? window_seconds : 5});
    return metadata;
}

auto idempotency_middleware(std::shared_ptr<idempotency_store> store, idempotency_options options)
    -> cnetmod::http::middleware_fn
{
    auto execute = [store = std::move(store), opts = std::move(options)](
                       cnetmod::http::request_context& request,
                       cnetmod::http::next_fn next) -> cnetmod::task<void> {
        if (!opts.enabled || !store)
        {
            co_await next();
            co_return;
        }
        const auto* endpoint = request.endpoint();
        const auto* policy = endpoint == nullptr ? nullptr : endpoint->metadata.find<idempotent_policy>();
        const auto* repeat_policy = endpoint == nullptr ? nullptr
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
        if (auto* actor = request.scope().find<idempotency_actor>())
            actor_hash = "user-" + std::to_string(actor->id);
        else if (!auth_header.empty())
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
            actor_hash =
                cnetboot::framework::crypto::sha256_hex(std::format("{}|{}", ip, ua)).substr(0, 16);
        }

        const auto raw_key = request.get_header(opts.header_name);

        const auto* rpc = endpoint->metadata.find<wire::contract>();
        std::optional<wire::negotiation> media;
        std::string canonical;
        std::string method{request.method()}, path{request.path()};
        if (rpc)
        {
            media = wire::negotiate(request, *rpc);
            if (!media)
                co_return;
            const auto bytes = co_await request.read_full_body();
            auto raw = wire::payload(bytes, media->input, rpc->max_bytes);
            auto dto = raw && rpc->normalize
                ? rpc->normalize(
                      *raw,
                      media->input == wire::format::protobuf || media->input == wire::format::grpc_proto)
                : std::nullopt;
            if (!dto)
            {
                respond_error(request, cnetboot::framework::error::error_code::request_invalid_argument);
                co_return;
            }
            method = rpc->verb;
            path = rpc->http_path;
            for (const auto& key : rpc->path_keys)
                path += "/" + cnetmod::http::url_encode(wire::route_parameter(request, key));
            auto query = wire::route_query(request);
            std::map<std::string, std::vector<std::string>> normalized;
            while (!query.empty())
            {
                auto sep = query.find('&');
                auto item = query.substr(0, sep);
                auto eq = item.find('=');
                auto key = cnetmod::http::url_decode(item.substr(0, eq));
                auto value = eq == item.npos ? std::string{}
                                             : cnetmod::http::url_decode(item.substr(eq + 1));
                normalized[key].push_back(std::move(value));
                if (sep == query.npos)
                    break;
                query.remove_prefix(sep + 1);
            }
            for (const auto& [key, values] : normalized)
                for (const auto& value : values)
                    path += "&" + cnetmod::http::url_encode(key) + "=" + cnetmod::http::url_encode(value);
            path = cnetboot::framework::crypto::sha256_hex(path);
            if (method != "GET" && method != "DELETE")
                canonical = std::move(*dto);
        }

        // Mode A: Automatic payload-fingerprint anti-repeat-submit (no client key required)
        if ((raw_key.empty() || policy == nullptr) && repeat_policy != nullptr &&
            (policy == nullptr || !policy->required))
        {
            const auto body = co_await request.read_full_body();
            const auto fp = cnetboot::framework::crypto::sha256_hex(
                rpc ? std::string_view{canonical} : body);
            const auto scope_key = std::format(
                "cnetboot:repeat:{}:{}:{}:{}:{}",
                tenant.empty() ? "default" : tenant,
                actor_hash,
                method,
                path,
                fp);

            const auto window = std::chrono::seconds{
                repeat_policy->window_seconds > 0 ? repeat_policy->window_seconds : 5
            };
            const auto claimed = co_await store->claim(scope_key, window);
            if (!claimed)
            {
                respond_error(request, cnetboot::framework::error::error_code::upstream_unavailable);
                co_return;
            }
            if (claimed->state != idempotency_claim_state::acquired)
            {
                respond_error(
                    request,
                    cnetboot::framework::error::error_code::request_idempotency_conflict,
                    "Duplicate submission detected; please wait before retrying");
                co_return;
            }

            renewal keep_alive{store, scope_key, claimed->owner, window};
            std::exception_ptr captured;
            try
            {
                co_await next();
            }
            catch (...)
            {
                captured = std::current_exception();
            }
            if (request.scope().find<commit_unknown_marker>())
            {
                co_await fence_unknown(*store, scope_key, claimed->owner);
                if (captured)
                    std::rethrow_exception(captured);
                co_return;
            }
            if (captured)
            {
                co_await store->abandon(scope_key, claimed->owner);
                std::rethrow_exception(captured);
            }
            const auto& trailers = request.resp().trailers();
            const auto grpc_status = trailers.find("grpc-status");
            if (request.resp().status_code() >= 500 ||
                (grpc_status != trailers.end() &&
                    (grpc_status->second == "13" || grpc_status->second == "14")))
                co_await store->abandon(scope_key, claimed->owner);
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
                respond_error(
                    request,
                    cnetboot::framework::error::error_code::request_invalid_argument,
                    "Idempotency-Key header is required");
                co_return;
            }
            co_await next();
            co_return;
        }

        if (!valid_idempotency_key(raw_key, opts.max_key_length))
        {
            respond_error(
                request,
                cnetboot::framework::error::error_code::request_invalid_argument,
                "Invalid Idempotency-Key header");
            co_return;
        }

        const auto scope_key = std::format(
            "cnetboot:idem:{}:{}:{}:{}:{}",
            tenant.empty() ? "default" : tenant,
            actor_hash,
            method,
            path,
            raw_key);

        const auto claimed = co_await store->claim(
            scope_key,
            std::chrono::seconds{opts.in_progress_ttl_seconds});
        if (!claimed)
        {
            respond_error(request, cnetboot::framework::error::error_code::upstream_unavailable);
            co_return;
        }

        if (claimed->state == idempotency_claim_state::in_progress)
        {
            respond_error(request, cnetboot::framework::error::error_code::request_idempotency_conflict);
            co_return;
        }

        if (claimed->replay && claimed->replay->content_type == unresolved)
        {
            respond_error(request, cnetboot::framework::error::error_code::system_commit_unknown);
            co_return;
        }
        if (claimed->state == idempotency_claim_state::completed && claimed->replay)
        {
            if (rpc)
            {
                const auto& cached = *claimed->replay;
                auto digest = cnetboot::framework::crypto::sha256_hex(canonical);
                if (cached.content_type != "dto/" + digest)
                {
                    respond_error(
                        request,
                        cnetboot::framework::error::error_code::request_idempotency_conflict);
                    co_return;
                }
                auto out = media->output == wire::format::protobuf ||
                        media->output == wire::format::grpc_proto
                    ? std::optional{cached.body}
                    : rpc->render(cached.body, false);
                if (!out)
                {
                    respond_error(request, cnetboot::framework::error::error_code::upstream_unavailable);
                    co_return;
                }
                co_await wire::invoke(
                    request,
                    *rpc,
                    *media,
                    cached.status_code,
                    [&](std::string_view) -> cnetmod::task<std::optional<std::string>> {
                        co_return std::move(out);
                    });
                request.resp().set_header("X-Idempotent-Replayed", "true");
                co_return;
            }
            request.resp()
                .set_status(claimed->replay->status_code)
                .set_header("Content-Type", claimed->replay->content_type)
                .set_header("X-Idempotent-Replayed", "true")
                .set_body(claimed->replay->body);
            co_return;
        }

        renewal keep_alive{
            store,
            scope_key,
            claimed->owner,
            std::chrono::seconds{opts.in_progress_ttl_seconds}
        };
        std::exception_ptr captured;
        try
        {
            co_await next();
        }
        catch (...)
        {
            captured = std::current_exception();
        }
        if (request.scope().find<commit_unknown_marker>())
        {
            co_await fence_unknown(*store, scope_key, claimed->owner);
            if (captured)
                std::rethrow_exception(captured);
            co_return;
        }
        if (captured)
        {
            co_await store->abandon(scope_key, claimed->owner);
            std::rethrow_exception(captured);
        }

        const int status = request.resp().status_code();
        if (status >= 500)
        {
            co_await store->abandon(scope_key, claimed->owner);
            co_return;
        }

        const auto ct = request.resp().get_header("Content-Type");
        cached_idempotent_response cached{
            .status_code = status,
            .content_type = ct.empty() ? std::string{"application/json"} : std::string{ct},
            .body = std::string{request.resp().body()},
        };
        if (rpc)
        {
            auto trailer = request.resp().trailers().find("grpc-status");
            if (trailer != request.resp().trailers().end() && trailer->second != "0")
            {
                co_await store->abandon(scope_key, claimed->owner);
                co_return;
            }
            auto raw = wire::payload(cached.body, media->output, cached.body.size());
            const bool binary = media->output == wire::format::protobuf ||
                media->output == wire::format::grpc_proto;
            auto dto = !raw ? std::nullopt
                : binary    ? std::optional{std::string(*raw)}
                            : rpc->render(*raw, true);
            if (status < 200 || status >= 300 || !dto)
            {
                co_await store->abandon(scope_key, claimed->owner);
                co_return;
            }
            cached.status_code = rpc->success_status;
            cached.content_type = "dto/" + cnetboot::framework::crypto::sha256_hex(canonical);
            cached.body = std::move(*dto);
        }
        const auto ttl = policy->ttl_seconds > 0 ? policy->ttl_seconds : opts.completed_ttl_seconds;
        auto saved = co_await store->complete(scope_key, claimed->owner, cached, std::chrono::seconds{ttl});
        if (!saved)
        {
            // The handler may already have committed. Never advise a blind retry.
            respond_error(request, cnetboot::framework::error::error_code::system_commit_unknown);
            co_return;
        }
        request.resp().set_header("X-Idempotent-Replayed", "false");
    };
    return [execute = std::move(execute)](
               cnetmod::http::request_context& req,
               cnetmod::http::next_fn next) -> cnetmod::task<void> {
        const auto* ep = req.endpoint();
        if (ep && ep->metadata.contains<wire::contract>() &&
            (ep->metadata.contains<idempotent_policy>() || ep->metadata.contains<repeat_submit_policy>()))
        {
            req.scope().bind(std::make_shared<deferred_idempotency>(deferred_idempotency{execute}));
            co_await next();
        }
        else
            co_await execute(req, std::move(next));
    };
}

} // namespace cnetboot::framework::web
