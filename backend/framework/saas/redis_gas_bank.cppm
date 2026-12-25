
export module cnetboot.framework.saas.redis_gas_bank;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;

export namespace cnetboot::framework::saas {


/**
 * @brief Distributed Redis Lua atomic implementation of gas_bank.
 *
 * Atomically enforces per-tenant concurrency limits and gas balance holds
 * across multiple backend instances with zero overselling.
 */
class redis_gas_bank final : public gas_bank
{
public:
    explicit redis_gas_bank(cnetmod::redis::redis_template& redis,
        ledger_sink sink = {}, std::string key_prefix = "cnetboot:saas:gas") noexcept;

    [[nodiscard]] auto credit(std::string_view tenant_id, std::int64_t amount)
        -> cnetmod::task<std::expected<std::int64_t, std::string>>;

    [[nodiscard]] auto balance(std::string_view tenant_id) const
        -> cnetmod::task<std::expected<std::int64_t, std::string>>;

    [[nodiscard]] auto reserve(const tenant_scope& scope,
        std::int64_t estimated_gas, std::string reference)
        -> cnetmod::task<std::expected<gas_reservation, gas_error>> override;

    auto settle(const gas_reservation& reservation, std::int64_t actual_gas)
        -> cnetmod::task<void> override;

    void abandon(const gas_reservation& reservation,
        std::int64_t consumed_gas) noexcept override;

private:
    [[nodiscard]] auto balance_key(std::string_view tenant_id) const -> std::string;
    [[nodiscard]] auto active_key(std::string_view tenant_id) const -> std::string;

    cnetmod::redis::redis_template* redis_;
    ledger_sink sink_;
    std::string key_prefix_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::framework::saas
