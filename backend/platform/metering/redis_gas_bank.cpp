module cnetboot.framework.saas.redis_gas_bank;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;

namespace cnetboot::framework::saas {
namespace {

// KEYS[1]=balance_key, KEYS[2]=active_key
// ARGV[1]=estimated_gas, ARGV[2]=max_concurrency, ARGV[3]=exempt(0|1)
// Returns: 1=ok, -1=insufficient_gas, -2=concurrency_limit_exceeded
constexpr cnetmod::redis::integer_script<2, 3> reserve_gas_lua =
    "local max_c = tonumber(ARGV[2]) "
    "local cur_c = tonumber(redis.call('GET', KEYS[2]) or '0') "
    "if max_c > 0 and cur_c >= max_c then return -2 end "
    "if tonumber(ARGV[3]) == 0 then "
    "  local est = tonumber(ARGV[1]) "
    "  local bal = tonumber(redis.call('GET', KEYS[1]) or '0') "
    "  if bal < est then return -1 end "
    "  redis.call('DECRBY', KEYS[1], est) "
    "end "
    "redis.call('INCR', KEYS[2]) "
    "return 1";

// KEYS[1]=balance_key, KEYS[2]=active_key
// ARGV[1]=refund_gas, ARGV[2]=exempt(0|1)
constexpr cnetmod::redis::integer_script<2, 2> settle_gas_lua =
    "local cur_c = tonumber(redis.call('GET', KEYS[2]) or '0') "
    "if cur_c > 0 then redis.call('DECR', KEYS[2]) end "
    "if tonumber(ARGV[2]) == 0 then "
    "  local ref = tonumber(ARGV[1]) "
    "  if ref > 0 then redis.call('INCRBY', KEYS[1], ref) end "
    "end "
    "return 1";

constexpr cnetmod::redis::integer_script<1, 1> credit_gas_lua =
    "return redis.call('INCRBY', KEYS[1], tonumber(ARGV[1]))";

constexpr cnetmod::redis::integer_script<1, 0> get_balance_lua =
    "return tonumber(redis.call('GET', KEYS[1]) or '0')";

using cnetboot::framework::now_ms;

} // namespace

redis_gas_bank::redis_gas_bank(
    cnetmod::redis::redis_template& redis,
    ledger_sink sink,
    std::string key_prefix) noexcept
    : redis_{&redis},
      sink_{std::move(sink)},
      key_prefix_{std::move(key_prefix)}
{}

auto redis_gas_bank::balance_key(std::string_view tenant_id) const -> std::string
{
    return std::format("{}:{}:balance", key_prefix_, tenant_id);
}

auto redis_gas_bank::active_key(std::string_view tenant_id) const -> std::string
{
    return std::format("{}:{}:active", key_prefix_, tenant_id);
}

auto redis_gas_bank::credit(std::string_view tenant_id, std::int64_t amount)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    if (tenant_id.empty() || amount <= 0)
        co_return std::unexpected{"invalid credit request"};
    const std::array<std::string, 1> keys{balance_key(tenant_id)};
    const std::array<std::string, 1> args{std::to_string(amount)};
    const auto res = co_await redis_->run(credit_gas_lua, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};
    co_return *res;
}

auto redis_gas_bank::balance(std::string_view tenant_id) const
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    const std::array<std::string, 1> keys{balance_key(tenant_id)};
    const std::array<std::string, 0> args{};
    const auto res = co_await redis_->run(get_balance_lua, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};
    co_return *res;
}

auto redis_gas_bank::reserve(const tenant_scope& scope, std::int64_t estimated_gas, std::string reference)
    -> cnetmod::task<std::expected<gas_reservation, gas_error>>
{
    if (estimated_gas < 0)
        co_return std::unexpected{gas_error::invalid_request};

    const auto& caps = scope.capsule();
    const std::array<std::string, 2> keys{balance_key(caps.tenant_id), active_key(caps.tenant_id)};
    const std::array<std::string, 3> args{
        std::to_string(estimated_gas),
        std::to_string(caps.max_concurrent_streams),
        caps.gas_exempt ? "1" : "0",
    };

    const auto res = co_await redis_->run(reserve_gas_lua, keys, args);
    if (!res)
    {
        logger::warn{
            "redis_gas_bank reserve failed: tenant={} err={}",
            caps.tenant_id,
            res.error().message()
        };
        co_return std::unexpected{gas_error::insufficient_gas};
    }
    if (*res == -2)
        co_return std::unexpected{gas_error::concurrency_limit_exceeded};
    if (*res == -1)
        co_return std::unexpected{gas_error::insufficient_gas};

    co_return gas_reservation{
        .reservation_id = std::format(
            "rgas-{}-{}",
            caps.tenant_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .tenant_id = caps.tenant_id,
        .reference = std::move(reference),
        .reserved_gas = caps.gas_exempt ? 0 : estimated_gas,
        .exempt = caps.gas_exempt,
    };
}

auto redis_gas_bank::settle(const gas_reservation& reservation, std::int64_t actual_gas)
    -> cnetmod::task<void>
{
    const auto clamped = reservation.exempt
        ? std::int64_t{0}
        : std::clamp<std::int64_t>(actual_gas, 0, reservation.reserved_gas);
    const auto refund = reservation.exempt ? std::int64_t{0} : (reservation.reserved_gas - clamped);

    const std::array<std::string, 2> keys{
        balance_key(reservation.tenant_id),
        active_key(reservation.tenant_id)
    };
    const std::array<std::string, 2> args{std::to_string(refund), reservation.exempt ? "1" : "0"};

    if (const auto res = co_await redis_->run(settle_gas_lua, keys, args); !res)
    {
        logger::warn{
            "redis_gas_bank settle failed: tenant={} res_id={} err={}",
            reservation.tenant_id,
            reservation.reservation_id,
            res.error().message()
        };
    }

    if (sink_ && clamped > 0)
    {
        sink_(
            ledger_entry{
                .reservation_id = reservation.reservation_id,
                .tenant_id = reservation.tenant_id,
                .debit_account = std::format("tenant:{}:balance", reservation.tenant_id),
                .credit_account = "revenue:ai_usage",
                .amount = clamped,
                .reference = reservation.reference,
                .settled_at_ms = now_ms(),
            });
    }
    co_return;
}

void redis_gas_bank::abandon(const gas_reservation& reservation, std::int64_t consumed_gas) noexcept
{
    logger::warn{
        "redis_gas_bank lease abandoned without async settle: tenant={} res_id={} consumed={}",
        reservation.tenant_id,
        reservation.reservation_id,
        consumed_gas
    };
}

} // namespace cnetboot::framework::saas
