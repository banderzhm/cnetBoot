module cnetboot.framework.security.jwt_session_store;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetmod.security.jwt;
import cnetboot.framework.error;

namespace cnetboot::security {
namespace {

    using error_code = cnetboot::framework::error::error_code;

    constexpr std::string_view session_index_key{
        "cnetboot:jwt:session:{sessions}:index"};
    constexpr cnetmod::redis::integer_script<3, 10> open_session_script =
        "redis.call('SET',KEYS[1],ARGV[1],'EX',ARGV[2]);"
        "redis.call('HSET',KEYS[2],'user_id',ARGV[3],'username',ARGV[4],"
        "'ip',ARGV[5],'user_agent',ARGV[6],'login_at',ARGV[8],"
        "'last_seen',ARGV[8],'location',ARGV[9],'isp',ARGV[10]);"
        "redis.call('EXPIRE',KEYS[2],ARGV[2]);"
        "redis.call('SADD',KEYS[3],ARGV[7]);return 1";
    constexpr cnetmod::redis::integer_script<3, 9> touch_session_metadata_script =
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
    constexpr cnetmod::redis::integer_script<5, 11> rotate_session_script =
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
    constexpr cnetmod::redis::integer_script<3, 1> revoke_session_script =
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
    std::array<std::string, 3> keys{jwt_session_key(id),
        session_metadata_key(id), std::string{session_index_key}};
    const auto now = utc_now_text();
    std::array<std::string, 10> arguments{std::move(*encoded),
        std::to_string(idle_timeout_.count()), std::to_string(record.user_id),
        record.username, activity.ip, jwt_session_activity::bounded_user_agent(activity.user_agent), id,
        now, activity.location, activity.isp};
    if (auto stored = co_await redis_->run(
            open_session_script, std::move(keys), std::move(arguments));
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

    std::array<std::string, 3> keys{jwt_session_key(session_id),
        session_metadata_key(session_id), std::string{session_index_key}};
    std::array<std::string, 9> arguments{std::to_string(record->user_id),
        record->username, activity.ip, jwt_session_activity::bounded_user_agent(activity.user_agent),
        utc_now_text(), std::to_string(idle_timeout_.count()),
        std::string{session_id}, activity.location, activity.isp};
    auto tracked = co_await redis_->run(
        touch_session_metadata_script, std::move(keys), std::move(arguments));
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
    std::array<std::string, 5> keys{jwt_session_key(session_id),
        jwt_session_key(replacement), session_metadata_key(session_id),
        session_metadata_key(replacement), std::string{session_index_key}};
    std::array<std::string, 11> arguments{
        std::move(*encoded), std::to_string(idle_timeout_.count()),
        std::string{session_id}, replacement, std::to_string(record.user_id),
        record.username, activity.ip, jwt_session_activity::bounded_user_agent(activity.user_agent),
        utc_now_text(), activity.location, activity.isp};
    auto rotated = co_await redis_->run(
        rotate_session_script, std::move(keys), std::move(arguments));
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
    std::array<std::string, 3> keys{jwt_session_key(session_id),
        session_metadata_key(session_id), std::string{session_index_key}};
    std::array<std::string, 1> arguments{std::string{session_id}};
    if (auto removed = co_await redis_->run(
            revoke_session_script, std::move(keys), std::move(arguments));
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

} // namespace cnetboot::security
