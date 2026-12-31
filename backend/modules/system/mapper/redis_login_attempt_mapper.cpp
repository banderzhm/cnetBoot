module cnetboot.system.mapper.redis_login_attempt_mapper;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.system.mapper.login_attempt_mapper;

namespace cnetboot::system {
namespace {

    // Refresh the sliding window and apply the threshold in one Redis operation.
    constexpr cnetmod::redis::integer_script<2, 3> increment_script = R"lua(
local failures = redis.call('INCR', KEYS[1])
redis.call('EXPIRE', KEYS[1], ARGV[1])
if failures >= tonumber(ARGV[2]) then
    redis.call('SET', KEYS[2], '1', 'EX', ARGV[3])
end
return failures
)lua";

    constexpr std::string_view key_prefix{"cnetboot:auth:"};

    [[nodiscard]] auto encode(std::string_view value) -> std::string
    {
        constexpr std::string_view digits{"0123456789abcdef"};
        std::string result;
        result.reserve(value.size() * 2);
        for (const auto character : value)
        {
            const auto byte = static_cast<unsigned char>(character);
            result.push_back(digits[byte >> 4]);
            result.push_back(digits[byte & 0x0f]);
        }
        return result;
    }

    [[nodiscard]] auto account_failures(std::string_view username) -> std::string
    {
        return std::format("{}fail:account:{}", key_prefix, encode(username));
    }

    [[nodiscard]] auto account_lock(std::string_view username) -> std::string
    {
        return std::format("{}lock:account:{}", key_prefix, encode(username));
    }

    [[nodiscard]] auto client_failures(std::string_view client) -> std::string
    {
        return std::format("{}fail:client:{}", key_prefix, encode(client));
    }

    [[nodiscard]] auto client_lock(std::string_view client) -> std::string
    {
        return std::format("{}lock:client:{}", key_prefix, encode(client));
    }

} // namespace

redis_login_attempt_mapper::redis_login_attempt_mapper(std::shared_ptr<cnetmod::redis::redis_template> redis)
    : redis_{std::move(redis)}
{
    if (!redis_) throw std::invalid_argument{"login attempt store requires Redis"};
}

auto redis_login_attempt_mapper::locked(std::string_view username, std::string_view client)
    -> cnetmod::task<std::expected<bool, std::error_code>>
{
    const std::vector<std::string> keys{account_lock(username), client_lock(client)};
    auto held = co_await redis_->mget(keys);
    if (!held) co_return std::unexpected{held.error()};
    co_return std::ranges::any_of(*held, [](const auto& value) { return value.has_value(); });
}

auto redis_login_attempt_mapper::increment(login_subject subject, std::string_view value, failure_rule rule)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    const bool account = subject == login_subject::account;
    const std::array<std::string, 2> keys{
        account ? account_failures(value) : client_failures(value),
        account ? account_lock(value) : client_lock(value)};
    const std::array<std::string, 3> args{std::to_string(rule.window.count()),
        std::to_string(rule.limit), std::to_string(rule.lock_duration.count())};
    auto updated = co_await redis_->run(increment_script, keys, args);
    if (!updated) co_return std::unexpected{updated.error()};
    co_return {};
}

auto redis_login_attempt_mapper::clear_account(std::string_view username)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    auto removed = co_await redis_->del(account_failures(username));
    if (!removed) co_return std::unexpected{removed.error()};
    co_return {};
}

} // namespace cnetboot::system
