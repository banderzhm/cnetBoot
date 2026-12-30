module cnetboot.framework.web.redis_stores;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.rate_limit;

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

} // namespace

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
    thread_local std::random_device rd;
    const auto owner = std::format("IN_PROGRESS|{:08x}{:08x}{:08x}{:08x}", rd(), rd(), rd(), rd());
    const std::array<std::string, 2> args{owner, ttl_s};
    const auto acquired = co_await redis_->eval_integer(claim_script, keys, args);
    if (!acquired)
        co_return std::unexpected{acquired.error().message()};
    if (*acquired == 1)
        co_return idempotency_claim_result{.state = idempotency_claim_state::acquired, .owner = owner};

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
    std::string_view owner, const cached_idempotent_response& response,
    std::chrono::seconds completed_ttl)
    -> cnetmod::task<std::expected<void, std::string>>
{
    constexpr std::string_view script =
        "if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end "
        "if ARGV[3]=='0' then redis.call('SET',KEYS[1],ARGV[2]) "
        "else redis.call('SET',KEYS[1],ARGV[2],'EX',ARGV[3]) end return 1";
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 3> args{std::string{owner}, encode_completed(response),
        std::to_string(completed_ttl.count())};
    auto saved = co_await redis_->eval_integer(script, keys, args);
    if (!saved) co_return std::unexpected{saved.error().message()};
    if (*saved != 1) co_return std::unexpected{std::string{"idempotency lease lost"}};
    co_return {};
}

auto redis_idempotency_store::renew(std::string_view key, std::string_view owner, std::chrono::seconds ttl)
    -> cnetmod::task<bool>
{
    constexpr std::string_view script =
        "if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end return redis.call('EXPIRE',KEYS[1],ARGV[2])";
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 2> args{std::string{owner}, std::to_string(ttl.count())};
    auto result = co_await redis_->eval_integer(script, keys, args);
    co_return result && *result == 1;
}

auto redis_idempotency_store::abandon(std::string_view key, std::string_view owner)
    -> cnetmod::task<void>
{
    constexpr std::string_view script =
        "if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end return redis.call('DEL',KEYS[1])";
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 1> args{std::string{owner}};
    (void)co_await redis_->eval_integer(script, keys, args);
}

redis_rate_limit_store::redis_rate_limit_store(
    cnetmod::redis::redis_template& redis) noexcept
    : redis_{&redis}
{
}

auto redis_rate_limit_store::allow(
    std::string_view key, double rate_per_second, double burst)
    -> cnetmod::task<std::expected<rate_limit_decision, std::string>>
{
    static constexpr std::string_view token_bucket_script =
        "local key=KEYS[1] "
        "local rate=tonumber(ARGV[1]) "
        "local burst=tonumber(ARGV[2]) "
        "local now_ms=tonumber(ARGV[3]) "
        "local data=redis.call('HMGET',key,'tokens','ts') "
        "local tokens=tonumber(data[1]) "
        "local ts=tonumber(data[2]) "
        "if not tokens or not ts then tokens=burst ts=now_ms else "
        "local delta=math.max(0,now_ms-ts)/1000.0 "
        "tokens=math.min(burst,tokens+delta*rate) ts=now_ms end "
        "local ttl=math.max(2,math.ceil((burst/rate)*2)) "
        "if tokens>=1.0 then "
        "tokens=tokens-1.0 "
        "redis.call('HMSET',key,'tokens',tostring(tokens),'ts',tostring(ts)) "
        "redis.call('EXPIRE',key,ttl) "
        "return math.floor(tokens) "
        "else "
        "local need=math.ceil(((1.0-tokens)/rate)*1000.0) "
        "redis.call('HMSET',key,'tokens',tostring(tokens),'ts',tostring(ts)) "
        "redis.call('EXPIRE',key,ttl) "
        "return -math.max(1,need) end";

    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto rate_str = std::format("{:.6f}", rate_per_second);
    const auto burst_str = std::format("{:.6f}", burst);
    const auto now_str = std::to_string(now_ms);
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 3> args{rate_str, burst_str, now_str};

    const auto res = co_await redis_->eval_integer(token_bucket_script, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};

    const auto limit = static_cast<std::int64_t>(burst);
    if (*res >= 0)
        co_return rate_limit_decision{
            .allowed = true,
            .limit = limit,
            .remaining = *res,
            .retry_after_seconds = 0,
        };

    const auto retry_sec = std::max<std::int64_t>(1, (-*res + 999) / 1000);
    co_return rate_limit_decision{
        .allowed = false,
        .limit = limit,
        .remaining = 0,
        .retry_after_seconds = retry_sec,
    };
}

} // namespace cnetboot::framework::web
