module cnetboot.framework.security.jwt_security;

import std;
import cnetboot.framework.web.idempotency;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware.jwt_auth;
import cnetmod.protocol.redis;
import cnetmod.orm;
import cnetmod.security.jwt;
import cnetmod.utils.concurrent_containers.striped_hash_map;
import cnetboot.framework.error;
import cnetboot.framework.security.current_user;
import cnetboot.framework.web.error_response;

namespace cnetboot::security {
namespace {

    using error_code = cnetboot::framework::error::error_code;


    constexpr std::size_t session_id_bytes{16};
    constexpr std::string_view session_index_key{
        "cnetboot:jwt:session:{sessions}:index"};
    constexpr std::string_view open_session_script =
        "redis.call('SET',KEYS[1],ARGV[1],'EX',ARGV[2]);"
        "redis.call('HSET',KEYS[2],'user_id',ARGV[3],'username',ARGV[4],"
        "'ip',ARGV[5],'user_agent',ARGV[6],'login_at',ARGV[8],"
        "'last_seen',ARGV[8],'location',ARGV[9],'isp',ARGV[10]);"
        "redis.call('EXPIRE',KEYS[2],ARGV[2]);"
        "redis.call('SADD',KEYS[3],ARGV[7]);return 1";
    constexpr std::string_view touch_session_metadata_script =
        "if redis.call('EXISTS',KEYS[1])==0 then return 0 end;"
        "redis.call('HSET',KEYS[2],'user_id',ARGV[1],'username',ARGV[2],"
        "'last_seen',ARGV[5]);"
        "if ARGV[3]~='' then redis.call('HSET',KEYS[2],'ip',ARGV[3]) end;"
        "if ARGV[4]~='' then redis.call('HSET',KEYS[2],'user_agent',ARGV[4]) end;"
        "if ARGV[8]~='' then redis.call('HSET',KEYS[2],'location',ARGV[8]) end;"
        "if ARGV[9]~='' then redis.call('HSET',KEYS[2],'isp',ARGV[9]) end;"
        "redis.call('HSETNX',KEYS[2],'login_at',ARGV[5]);"
        "redis.call('EXPIRE',KEYS[2],ARGV[6]);"
        "redis.call('SADD',KEYS[3],ARGV[7]);return 1";
    constexpr std::string_view rotate_session_script =
        "if redis.call('EXISTS',KEYS[1])==0 then return 0 end;"
        "redis.call('SET',KEYS[2],ARGV[1],'EX',ARGV[2]);"
        "local metadata=redis.call('HGETALL',KEYS[3]);"
        "if #metadata>0 then redis.call('HSET',KEYS[4],unpack(metadata)) end;"
        "redis.call('HSET',KEYS[4],'user_id',ARGV[5],'username',ARGV[6],"
        "'last_seen',ARGV[9]);"
        "if ARGV[7]~='' then redis.call('HSET',KEYS[4],'ip',ARGV[7]) end;"
        "if ARGV[8]~='' then redis.call('HSET',KEYS[4],'user_agent',ARGV[8]) end;"
        "if ARGV[10]~='' then redis.call('HSET',KEYS[4],'location',ARGV[10]) end;"
        "if ARGV[11]~='' then redis.call('HSET',KEYS[4],'isp',ARGV[11]) end;"
        "redis.call('HSETNX',KEYS[4],'login_at',ARGV[9]);"
        "redis.call('EXPIRE',KEYS[4],ARGV[2]);"
        "redis.call('DEL',KEYS[1],KEYS[3]);"
        "redis.call('SREM',KEYS[5],ARGV[3]);"
        "redis.call('SADD',KEYS[5],ARGV[4]);return 1";
    constexpr std::string_view revoke_session_script =
        "redis.call('DEL',KEYS[1],KEYS[2]);"
        "redis.call('SREM',KEYS[3],ARGV[1]);return 1";

    [[nodiscard]] auto session_metadata_key(std::string_view session_id)
        -> std::string
    {
        return std::string{"cnetboot:jwt:session:{sessions}:metadata:"} +
            std::string{session_id};
    }

    [[nodiscard]] auto utc_now_text() -> std::string
    {
        const auto now = std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now());
        const auto day = std::chrono::floor<std::chrono::days>(now);
        const std::chrono::year_month_day calendar{day};
        const std::chrono::hh_mm_ss clock{now - day};
        return std::format("{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}Z",
            static_cast<int>(calendar.year()),
            static_cast<unsigned>(calendar.month()),
            static_cast<unsigned>(calendar.day()),
            static_cast<long long>(clock.hours().count()),
            static_cast<long long>(clock.minutes().count()),
            static_cast<long long>(clock.seconds().count()));
    }

    [[nodiscard]] auto bounded_user_agent(std::string_view value) -> std::string
    {
        constexpr std::size_t maximum{512};
        return std::string{value.substr(0, std::min(value.size(), maximum))};
    }

    [[nodiscard]] auto field_value(
        const std::vector<std::pair<std::string, std::string>>& fields,
        std::string_view name) -> std::string
    {
        const auto found = std::ranges::find(fields, name,
            &std::pair<std::string, std::string>::first);
        return found == fields.end() ? std::string{} : found->second;
    }

    [[nodiscard]] auto parse_int64(std::string_view value)
        -> std::optional<std::int64_t>
    {
        std::int64_t result{};
        const auto parsed = std::from_chars(
            value.data(), value.data() + value.size(), result);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != value.data() + value.size())
            return std::nullopt;
        return result;
    }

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
        return value.size() == session_id_bytes * 2 &&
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
                .user_agent = bounded_user_agent(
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

auto jwt_session_key(std::string_view session_id) -> std::string
{
    return std::string{"cnetboot:jwt:session:{sessions}:"} +
        std::string{session_id};
}

jwt_session_store::jwt_session_store(
    std::shared_ptr<cnetmod::redis::redis_template> redis,
    std::chrono::seconds idle_timeout)
    : redis_{std::move(redis)},
      idle_timeout_{idle_timeout}
{
    if (!redis_)
        throw std::invalid_argument{"jwt session store requires a redis template"};
    if (idle_timeout_.count() <= 0)
        throw std::invalid_argument{"jwt session idle timeout must be positive"};
}

auto jwt_session_store::open(const jwt_session_record& record,
    const jwt_session_activity& activity)
    -> cnetmod::task<std::expected<std::string, error_code>>
{
    auto encoded = cnetmod::json::write(record);
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};
    auto id = cnetmod::security::generate_secure_token(session_id_bytes);
    const std::vector<std::string> keys{jwt_session_key(id),
        session_metadata_key(id), std::string{session_index_key}};
    const auto now = utc_now_text();
    const std::vector<std::string> arguments{std::move(*encoded),
        std::to_string(idle_timeout_.count()), std::to_string(record.user_id),
        record.username, activity.ip, bounded_user_agent(activity.user_agent), id,
        now, activity.location, activity.isp};
    if (auto stored = co_await redis_->eval_integer(
            open_session_script, keys, arguments);
        !stored)
    {
        logger::warn{"jwt session store unavailable: {}", stored.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    co_return id;
}

auto jwt_session_store::touch(std::string_view session_id,
    const jwt_session_activity& activity)
    -> cnetmod::task<std::expected<std::optional<jwt_session_record>, error_code>>
{
    auto value = co_await redis_->getex(
        jwt_session_key(session_id), idle_timeout_);
    if (!value)
    {
        logger::warn{"jwt session store unavailable: {}",
            value.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    if (!*value)
        co_return std::optional<jwt_session_record>{};
    auto record = cnetmod::json::parse<jwt_session_record>(**value);
    if (!record)
        co_return std::optional<jwt_session_record>{};

    const std::vector<std::string> keys{jwt_session_key(session_id),
        session_metadata_key(session_id), std::string{session_index_key}};
    const std::vector<std::string> arguments{std::to_string(record->user_id),
        record->username, activity.ip, bounded_user_agent(activity.user_agent),
        utc_now_text(), std::to_string(idle_timeout_.count()),
        std::string{session_id}, activity.location, activity.isp};
    auto tracked = co_await redis_->eval_integer(
        touch_session_metadata_script, keys, arguments);
    if (!tracked)
    {
        logger::warn{"jwt session activity update unavailable: {}",
            tracked.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    co_return std::optional<jwt_session_record>{std::move(*record)};
}

auto jwt_session_store::rotate(std::string_view session_id,
    const jwt_session_record& record, const jwt_session_activity& activity)
    -> cnetmod::task<std::expected<std::string, error_code>>
{
    auto encoded = cnetmod::json::write(record);
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};

    auto replacement = cnetmod::security::generate_secure_token(
        session_id_bytes);
    const std::vector<std::string> keys{jwt_session_key(session_id),
        jwt_session_key(replacement), session_metadata_key(session_id),
        session_metadata_key(replacement), std::string{session_index_key}};
    const std::vector<std::string> arguments{
        std::move(*encoded), std::to_string(idle_timeout_.count()),
        std::string{session_id}, replacement, std::to_string(record.user_id),
        record.username, activity.ip, bounded_user_agent(activity.user_agent),
        utc_now_text(), activity.location, activity.isp};
    auto rotated = co_await redis_->eval_integer(
        rotate_session_script, keys, arguments);
    if (!rotated)
    {
        logger::warn{"jwt session rotation unavailable: {}",
            rotated.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    if (*rotated == 0)
        co_return std::unexpected{error_code::auth_token_invalid};
    co_return replacement;
}

auto jwt_session_store::revoke(std::string_view session_id)
    -> cnetmod::task<std::expected<void, error_code>>
{
    const std::vector<std::string> keys{jwt_session_key(session_id),
        session_metadata_key(session_id), std::string{session_index_key}};
    const std::vector<std::string> arguments{std::string{session_id}};
    if (auto removed = co_await redis_->eval_integer(
            revoke_session_script, keys, arguments);
        !removed)
    {
        logger::warn{"jwt session store unavailable: {}", removed.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    co_return std::expected<void, error_code>{};
}

auto jwt_session_store::list()
    -> cnetmod::task<std::expected<std::vector<jwt_online_session>, error_code>>
{
    auto ids = co_await redis_->sscan_all(session_index_key);
    if (!ids)
    {
        logger::warn{"jwt session index unavailable: {}", ids.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    if (ids->empty())
        co_return std::vector<jwt_online_session>{};

    std::vector<std::string> auth_keys;
    auth_keys.reserve(ids->size());
    for (const auto& id : *ids)
        auth_keys.push_back(jwt_session_key(id));
    auto auth_values = co_await redis_->mget(auth_keys);
    if (!auth_values)
    {
        logger::warn{"jwt session list unavailable: {}",
            auth_values.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }

    std::vector<jwt_online_session> result;
    result.reserve(ids->size());
    for (std::size_t index = 0; index < ids->size(); ++index)
    {
        const auto& id = (*ids)[index];
        if (index >= auth_values->size() || !(*auth_values)[index])
        {
            (void)co_await redis_->srem(session_index_key, id);
            (void)co_await redis_->del(session_metadata_key(id));
            continue;
        }
        auto fields = co_await redis_->hgetall(session_metadata_key(id));
        if (!fields)
        {
            logger::warn{"jwt session metadata unavailable: {}",
                fields.error().message()};
            co_return std::unexpected{error_code::upstream_unavailable};
        }
        const auto user_id = parse_int64(field_value(*fields, "user_id"));
        if (!user_id || *user_id <= 0)
            continue;
        result.push_back(jwt_online_session{
            .session_id = id,
            .user_id = *user_id,
            .username = field_value(*fields, "username"),
            .ip = field_value(*fields, "ip"),
            .user_agent = field_value(*fields, "user_agent"),
            .location = field_value(*fields, "location"),
            .isp = field_value(*fields, "isp"),
            .login_at = field_value(*fields, "login_at"),
            .last_seen = field_value(*fields, "last_seen"),
        });
    }
    std::ranges::sort(result, std::greater{}, &jwt_online_session::last_seen);
    co_return result;
}

auto jwt_session_store::revoke_user(std::int64_t user_id)
    -> cnetmod::task<std::expected<std::size_t, error_code>>
{
    auto sessions = co_await list();
    if (!sessions)
        co_return std::unexpected{sessions.error()};
    std::size_t revoked{};
    for (const auto& session : *sessions)
    {
        if (session.user_id != user_id)
            continue;
        auto removed = co_await revoke(session.session_id);
        if (!removed)
            co_return std::unexpected{removed.error()};
        ++revoked;
    }
    co_return revoked;
}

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
