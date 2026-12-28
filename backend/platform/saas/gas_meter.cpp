
module cnetboot.framework.saas.gas_meter;

import std;
import cnetmod.coro.task;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;

namespace cnetboot::framework::saas {
namespace {

using cnetboot::framework::now_ms;

[[nodiscard]] auto scaled_bps(std::int64_t base, std::int64_t multiplier_bps,
    bool apply) noexcept -> std::int64_t
{
    if (!apply || multiplier_bps <= 10000)
        return base;
    return (base * multiplier_bps + 9999) / 10000;
}

} // namespace

auto gas_pricing::chunk_estimate(std::size_t bytes, bool is_reasoning,
    bool fast_mode) const noexcept -> std::int64_t
{
    if (bytes == 0)
        return 0;
    // Approximate ~4 UTF-8 bytes per token; charge at least 1 unit per non-empty chunk.
    const auto approx_tokens = std::max<std::int64_t>(1, static_cast<std::int64_t>((bytes + 3) / 4));
    const auto rate = is_reasoning ? reasoning_per_1k : output_per_1k;
    const auto base = std::max<std::int64_t>(1, (approx_tokens * rate + 999) / 1000);
    return scaled_bps(base, fast_mode_multiplier_bps, fast_mode);
}

auto gas_pricing::exact_cost(int tokens_in, int tokens_out, int reasoning_tokens,
    bool fast_mode) const noexcept -> std::int64_t
{
    const auto in_cost = tokens_in > 0 ? (static_cast<std::int64_t>(tokens_in) * input_per_1k + 999) / 1000 : 0;
    const auto out_cost = tokens_out > 0 ? (static_cast<std::int64_t>(tokens_out) * output_per_1k + 999) / 1000 : 0;
    const auto reason_cost = reasoning_tokens > 0
        ? (static_cast<std::int64_t>(reasoning_tokens) * reasoning_per_1k + 999) / 1000
        : 0;
    return scaled_bps(in_cost + out_cost + reason_cost, fast_mode_multiplier_bps, fast_mode);
}

gas_lease::gas_lease(gas_bank* bank, gas_reservation reservation) noexcept
    : bank_{bank},
      reservation_{std::move(reservation)},
      settled_{bank == nullptr}
{
}

gas_lease::gas_lease(gas_lease&& other) noexcept
    : bank_{std::exchange(other.bank_, nullptr)},
      reservation_{std::move(other.reservation_)},
      consumed_{std::exchange(other.consumed_, 0)},
      settled_{std::exchange(other.settled_, true)}
{
}

auto gas_lease::operator=(gas_lease&& other) noexcept -> gas_lease&
{
    if (this != &other)
    {
        if (!settled_ && bank_ != nullptr)
            bank_->abandon(reservation_, consumed_);
        bank_ = std::exchange(other.bank_, nullptr);
        reservation_ = std::move(other.reservation_);
        consumed_ = std::exchange(other.consumed_, 0);
        settled_ = std::exchange(other.settled_, true);
    }
    return *this;
}

gas_lease::~gas_lease()
{
    if (!settled_ && bank_ != nullptr)
        bank_->abandon(reservation_, consumed_);
}

auto gas_lease::reservation() const noexcept -> const gas_reservation& { return reservation_; }
auto gas_lease::consumed() const noexcept -> std::int64_t { return consumed_; }
auto gas_lease::settled() const noexcept -> bool { return settled_; }

auto gas_lease::remaining() const noexcept -> std::int64_t
{
    if (reservation_.exempt)
        return std::numeric_limits<std::int64_t>::max();
    return std::max<std::int64_t>(0, reservation_.reserved_gas - consumed_);
}

auto gas_lease::consume(std::int64_t units) noexcept -> bool
{
    if (units <= 0)
        return true;
    if (reservation_.exempt)
    {
        consumed_ += units;
        return true;
    }
    if (consumed_ + units > reservation_.reserved_gas)
        return false;
    consumed_ += units;
    return true;
}

auto gas_lease::settle(std::int64_t actual_gas) -> cnetmod::task<void>
{
    if (settled_ || bank_ == nullptr)
        co_return;
    settled_ = true;
    co_await bank_->settle(reservation_, std::max<std::int64_t>(0, actual_gas));
}

in_memory_gas_bank::in_memory_gas_bank(ledger_sink sink) noexcept
    : sink_{std::move(sink)}
{
}

void in_memory_gas_bank::credit(std::string_view tenant_id, std::int64_t amount)
{
    if (tenant_id.empty() || amount <= 0)
        return;
    std::scoped_lock lock{mutex_};
    accounts_[std::string{tenant_id}].balance += amount;
}

auto in_memory_gas_bank::clawback(std::string_view tenant_id, std::int64_t amount) -> std::int64_t
{
    if (tenant_id.empty() || amount <= 0)
        return 0;
    std::scoped_lock lock{mutex_};
    const auto it = accounts_.find(tenant_id);
    if (it == accounts_.end() || it->second.balance <= 0)
        return 0;
    const auto reclaimed = std::min(it->second.balance, amount);
    it->second.balance -= reclaimed;
    return reclaimed;
}

auto in_memory_gas_bank::balance(std::string_view tenant_id) const -> std::int64_t
{
    std::scoped_lock lock{mutex_};
    const auto it = accounts_.find(tenant_id);
    return it != accounts_.end() ? it->second.balance : 0;
}

auto in_memory_gas_bank::active_streams(std::string_view tenant_id) const -> std::uint32_t
{
    std::scoped_lock lock{mutex_};
    const auto it = accounts_.find(tenant_id);
    return it != accounts_.end() ? it->second.active : 0;
}

auto in_memory_gas_bank::reserve(const tenant_scope& scope,
    std::int64_t estimated_gas, std::string reference)
    -> cnetmod::task<std::expected<gas_reservation, gas_error>>
{
    if (estimated_gas < 0)
        co_return std::unexpected{gas_error::invalid_request};

    const auto& caps = scope.capsule();
    const auto id = std::format("gas-{}-{}", caps.tenant_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);

    std::scoped_lock lock{mutex_};
    auto& account = accounts_[caps.tenant_id];
    if (caps.max_concurrent_streams > 0 && account.active >= caps.max_concurrent_streams)
        co_return std::unexpected{gas_error::concurrency_limit_exceeded};

    if (!caps.gas_exempt)
    {
        if (account.balance < estimated_gas)
            co_return std::unexpected{gas_error::insufficient_gas};
        account.balance -= estimated_gas;
    }
    ++account.active;

    co_return gas_reservation{
        .reservation_id = id,
        .tenant_id = caps.tenant_id,
        .reference = std::move(reference),
        .reserved_gas = caps.gas_exempt ? 0 : estimated_gas,
        .exempt = caps.gas_exempt,
    };
}

void in_memory_gas_bank::finalize_locked(const gas_reservation& reservation,
    std::int64_t actual_gas, std::optional<ledger_entry>& emitted)
{
    auto& account = accounts_[reservation.tenant_id];
    if (account.active > 0)
        --account.active;

    const auto clamped_actual = reservation.exempt
        ? std::int64_t{0}
        : std::clamp<std::int64_t>(actual_gas, 0, reservation.reserved_gas);

    if (!reservation.exempt)
    {
        const auto refund = reservation.reserved_gas - clamped_actual;
        account.balance += refund;
    }

    if (sink_ && clamped_actual > 0)
    {
        emitted = ledger_entry{
            .reservation_id = reservation.reservation_id,
            .tenant_id = reservation.tenant_id,
            .debit_account = std::format("tenant:{}:balance", reservation.tenant_id),
            .credit_account = "revenue:ai_usage",
            .amount = clamped_actual,
            .reference = reservation.reference,
            .settled_at_ms = now_ms(),
        };
    }
}

auto in_memory_gas_bank::settle(const gas_reservation& reservation,
    std::int64_t actual_gas) -> cnetmod::task<void>
{
    std::optional<ledger_entry> emitted;
    {
        std::scoped_lock lock{mutex_};
        finalize_locked(reservation, actual_gas, emitted);
    }
    if (emitted && sink_)
        sink_(*emitted);
    co_return;
}

void in_memory_gas_bank::abandon(const gas_reservation& reservation,
    std::int64_t consumed_gas) noexcept
{
    std::optional<ledger_entry> emitted;
    {
        std::scoped_lock lock{mutex_};
        finalize_locked(reservation, consumed_gas, emitted);
    }
    if (emitted && sink_)
        sink_(*emitted);
}

} // namespace cnetboot::framework::saas
