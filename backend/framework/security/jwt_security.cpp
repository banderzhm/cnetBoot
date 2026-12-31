module cnetboot.framework.security.jwt_security;

import std;
import cnetboot.framework.web.idempotency;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware.jwt_auth;
import cnetmod.orm;
import cnetmod.security.jwt;
import cnetmod.utils.concurrent_containers.striped_hash_map;
import cnetboot.framework.error;
import cnetboot.framework.security.current_user;
import cnetboot.framework.web.error_response;

namespace cnetboot::security {
namespace {

    using error_code = cnetboot::framework::error::error_code;

    [[nodiscard]] auto parse_user_id(std::string_view subject)
        -> std::optional<std::int64_t>
    {
        std::int64_t result{};
        const auto parsed = std::from_chars(
            subject.data(), subject.data() + subject.size(), result);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != subject.data() + subject.size() || result <= 0)
            return std::nullopt;
        return result;
    }

    [[nodiscard]] auto well_formed_session_id(std::string_view value) -> bool
    {
        return value.size() == jwt_session_store::session_id_bytes * 2 &&
            std::ranges::all_of(value,
                [](unsigned char character) { return std::isxdigit(character) != 0; });
    }


    struct authentication_failure_code
    {
        error_code code;
    };

    [[nodiscard]] auto code_for(cnetmod::jwt_auth_reason reason) noexcept -> error_code
    {
        switch (reason)
        {
        case cnetmod::jwt_auth_reason::missing_credentials:
            return error_code::auth_token_missing;
        case cnetmod::jwt_auth_reason::expired_credentials:
            return error_code::auth_token_expired;
        case cnetmod::jwt_auth_reason::unavailable:
            return error_code::upstream_unavailable;
        case cnetmod::jwt_auth_reason::malformed_credentials:
        case cnetmod::jwt_auth_reason::invalid_credentials:
            break;
        }
        return error_code::auth_token_invalid;
    }

    [[nodiscard]] auto reason_for(error_code code) noexcept -> cnetmod::jwt_auth_reason
    {
        switch (code)
        {
        case error_code::upstream_unavailable:
            return cnetmod::jwt_auth_reason::unavailable;
        case error_code::auth_token_expired:
            return cnetmod::jwt_auth_reason::expired_credentials;
        default:
            return cnetmod::jwt_auth_reason::invalid_credentials;
        }
    }


    [[nodiscard]] auto reject(cnetmod::http::request_context& request, error_code code)
        -> cnetmod::jwt_auth_failure
    {
        request.scope().bind(std::make_shared<authentication_failure_code>(
            authentication_failure_code{.code = code}));
        const auto entry = cnetboot::framework::error::find(code);
        return cnetmod::jwt_auth_failure{
            .status = entry ? entry->http_status : cnetmod::http::status::unauthorized,
            .message = entry ? std::string{entry->name} : std::string{"AUTH.TOKEN_INVALID"},
            .reason = reason_for(code),
        };
    }


    class principal_cache
    {
    public:
        explicit principal_cache(std::chrono::seconds ttl)
            : ttl_{ttl}
        {
        }

        [[nodiscard]] auto find(std::int64_t user_id) const
            -> std::shared_ptr<const authenticated_context>
        {
            if (ttl_.count() <= 0)
                return nullptr;
            const auto found = entries_.find(user_id);
            if (!found || (*found)->expires_at <= std::chrono::steady_clock::now())
                return nullptr;
            return (*found)->context;
        }

        void store(std::int64_t user_id,
            std::shared_ptr<const authenticated_context> context)
        {
            if (ttl_.count() <= 0)
                return;
            const auto now = std::chrono::steady_clock::now();
            entries_.insert_or_assign(user_id,
                std::make_shared<const entry>(entry{
                    .context = std::move(context), .expires_at = now + ttl_}));
            sweep(now);
        }

        void erase(std::int64_t user_id)
        {
            (void)entries_.erase(user_id);
        }

    private:
        struct entry
        {
            std::shared_ptr<const authenticated_context> context;
            std::chrono::steady_clock::time_point expires_at;
        };


        void sweep(std::chrono::steady_clock::time_point now)
        {
            const auto now_ticks = now.time_since_epoch().count();
            auto previous = last_sweep_.load(std::memory_order_acquire);
            const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(ttl_)
                                    .count();
            if (now_ticks - previous < period ||
                !last_sweep_.compare_exchange_strong(previous, now_ticks,
                    std::memory_order_acq_rel, std::memory_order_acquire))
                return;
            (void)entries_.erase_if(
                [now](const std::int64_t&, const std::shared_ptr<const entry>& item)
                { return item->expires_at <= now; });
        }

        std::chrono::seconds ttl_;
        cnetmod::concurrent_containers::striped_hash_map<std::int64_t,
            std::shared_ptr<const entry>>
            entries_;
        std::atomic<std::chrono::steady_clock::rep> last_sweep_{};
    };

    struct security_state
    {
        explicit security_state(jwt_security_options configured)
            : options{std::move(configured)},
              principals{options.principal_cache_ttl}
        {
        }

        jwt_security_options options;
        principal_cache principals;
    };


    [[nodiscard]] auto principal_for(security_state& state, std::int64_t user_id)
        -> cnetmod::task<std::expected<std::shared_ptr<const authenticated_context>, error_code>>
    {
        if (auto cached = state.principals.find(user_id))
            co_return cached;
        auto loaded = co_await state.options.load_principal(user_id);
        if (!loaded)
            co_return std::unexpected{loaded.error()};
        auto shared = std::make_shared<const authenticated_context>(std::move(*loaded));
        state.principals.store(user_id, shared);
        co_return shared;
    }


    [[nodiscard]] auto authenticate_request(security_state& state,
        cnetmod::http::request_context& request, std::string_view token)
        -> cnetmod::task<std::expected<void, cnetmod::jwt_auth_failure>>
    {
        const auto& settings = *state.options.settings;
        auto& executor = *state.options.executor;
        auto claims = co_await cnetmod::security::verify_jwt(executor.cpu_pool(),
            executor.event_loop(), token, settings.secret);
        if (!claims || claims->issuer != settings.issuer)
            co_return std::unexpected(reject(request, error_code::auth_token_invalid));
        if (cnetmod::security::is_jwt_expired(*claims))
            co_return std::unexpected(reject(request, error_code::auth_token_expired));

        const auto id = parse_user_id(claims->subject);
        const auto session = claims->custom.find("sid");
        if (!id || session == claims->custom.end() ||
            !well_formed_session_id(session->second))
            co_return std::unexpected(reject(request, error_code::auth_token_invalid));

        auto& sessions = *state.options.sessions;
        auto record = co_await sessions.touch(session->second,
            jwt_session_activity{
                .ip = cnetmod::http::resolve_client_ip(
                    request, state.options.trusted_proxies),
                .user_agent = jwt_session_activity::bounded_user_agent(
                    request.get_header("User-Agent")),
            });
        if (!record)
            co_return std::unexpected(reject(request, record.error()));
        if (!*record || (*record)->user_id != *id || (*record)->username.empty())
            co_return std::unexpected(reject(request, error_code::auth_token_invalid));

        auto principal = co_await principal_for(state, *id);
        if (!principal)
        {

            if (principal.error() != error_code::upstream_unavailable)
                (void)co_await sessions.revoke(session->second);
            co_return std::unexpected(reject(request, principal.error()));
        }
        if ((*record)->username != (*principal)->user.username ||
            (*record)->department_id != (*principal)->user.department_id)
        {

            state.principals.erase(*id);
            (void)co_await sessions.revoke(session->second);
            co_return std::unexpected(reject(request, error_code::auth_token_invalid));
        }

        request.scope().bind(std::make_shared<current_user>((*principal)->user));
        if (request.scope().find<cnetboot::framework::web::deferred_idempotency>())
            request.scope().bind(std::make_shared<cnetboot::framework::web::idempotency_actor>(
                cnetboot::framework::web::idempotency_actor{(*principal)->user.id}));
        request.scope().bind(std::make_shared<jwt_session_id>(
            jwt_session_id{.value = session->second}));
        request.scope().bind(std::make_shared<cnetmod::orm::data_permission_scope>(
            (*principal)->data_permission));
        co_return {};
    }

} // namespace

auto jwt_security(jwt_security_options options) -> cnetmod::http::middleware_fn
{
    if (options.settings == nullptr || options.executor == nullptr ||
        !options.sessions || !options.load_principal)
        throw std::invalid_argument(
            "jwt security requires settings, executor, session store and principal loader");
    auto state = std::make_shared<security_state>(std::move(options));
    auto authenticate = [state](cnetmod::http::request_context& request,
                            std::string_view token)
        -> cnetmod::task<std::expected<void, cnetmod::jwt_auth_failure>>
    {
        return authenticate_request(*state, request, token);
    };

    auto on_failure = [](cnetmod::http::request_context& request,
                          const cnetmod::jwt_auth_failure& failure)
    {
        const auto* precise = request.scope().find<authentication_failure_code>();
        cnetboot::framework::web::respond_error(request,
            precise != nullptr ? precise->code : code_for(failure.reason));
    };

    // Route policy comes from endpoint metadata; unmatched paths reach the
    // router and answer 404 or 405. If an upstream middleware (such as
    // api_key_auth_middleware) already bound a verified current_user, honor it.
    auto inner = cnetmod::jwt_auth({
        .authenticate_async = std::move(authenticate),
        .on_failure = std::move(on_failure),
    });
    return [inner = std::move(inner)](cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        if (request.scope().find<current_user>() != nullptr)
        {
            co_await next();
            co_return;
        }
        co_await inner(request, std::move(next));
    };
}

} // namespace cnetboot::security
