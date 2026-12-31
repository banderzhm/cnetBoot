
export module cnetboot.framework.saas.gas_meter;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::saas {


enum class gas_error
{
    insufficient_gas,
    concurrency_limit_exceeded,
    invalid_request,
};


struct gas_pricing
{
    std::int64_t input_per_1k{1};
    std::int64_t output_per_1k{3};
    std::int64_t reasoning_per_1k{4};
    /// Fixed-point multiplier in basis points (10000 = 1.0x, 20000 = 2.0x).
    std::int64_t fast_mode_multiplier_bps{20000};

    [[nodiscard]] auto chunk_estimate(std::size_t bytes, bool is_reasoning,
        bool fast_mode) const noexcept -> std::int64_t;

    [[nodiscard]] auto exact_cost(int tokens_in, int tokens_out,
        int reasoning_tokens, bool fast_mode) const noexcept -> std::int64_t;
};


struct ledger_entry
{
    std::string reservation_id;
    std::string tenant_id;
    std::string debit_account;
    std::string credit_account;
    std::int64_t amount{};
    std::string reference;
    std::int64_t settled_at_ms{};
};


using ledger_sink = std::function<void(const ledger_entry&)>;


struct gas_reservation
{
    std::string reservation_id;
    std::string tenant_id;
    std::string reference;
    std::int64_t reserved_gas{};
    bool exempt{false};
};


class gas_bank
{
public:
    virtual ~gas_bank() = default;

    [[nodiscard]] virtual auto reserve(const tenant_scope& scope,
        std::int64_t estimated_gas, std::string reference)
        -> cnetmod::task<std::expected<gas_reservation, gas_error>> = 0;

    virtual auto settle(const gas_reservation& reservation,
        std::int64_t actual_gas) -> cnetmod::task<void> = 0;

    virtual void abandon(const gas_reservation& reservation,
        std::int64_t consumed_gas) noexcept = 0;
};


class gas_lease
{
public:
    gas_lease() noexcept = default;
    gas_lease(gas_bank* bank, gas_reservation reservation) noexcept;

    gas_lease(const gas_lease&) = delete;
    auto operator=(const gas_lease&) -> gas_lease& = delete;
    gas_lease(gas_lease&& other) noexcept;
    auto operator=(gas_lease&& other) noexcept -> gas_lease&;
    ~gas_lease();

    [[nodiscard]] auto reservation() const noexcept -> const gas_reservation&;
    [[nodiscard]] auto consumed() const noexcept -> std::int64_t;
    [[nodiscard]] auto remaining() const noexcept -> std::int64_t;
    [[nodiscard]] auto settled() const noexcept -> bool;

    /// Deducts streaming gas; returns false when reserved gas is exhausted.
    [[nodiscard]] auto consume(std::int64_t units) noexcept -> bool;

    auto settle(std::int64_t actual_gas) -> cnetmod::task<void>;

private:
    gas_bank* bank_{nullptr};
    gas_reservation reservation_{};
    std::int64_t consumed_{0};
    bool settled_{true};
};


class in_memory_gas_bank final : public gas_bank
{
public:
    explicit in_memory_gas_bank(ledger_sink sink = {});

    void credit(std::string_view tenant_id, std::int64_t amount);
    /// Reclaims up to `amount` gas on refund clawback, clamping balance at zero.
    auto clawback(std::string_view tenant_id, std::int64_t amount) -> std::int64_t;
    [[nodiscard]] auto balance(std::string_view tenant_id) const -> std::int64_t;
    [[nodiscard]] auto active_streams(std::string_view tenant_id) const -> std::uint32_t;

    [[nodiscard]] auto reserve(const tenant_scope& scope,
        std::int64_t estimated_gas, std::string reference)
        -> cnetmod::task<std::expected<gas_reservation, gas_error>> override;

    auto settle(const gas_reservation& reservation, std::int64_t actual_gas)
        -> cnetmod::task<void> override;

    void abandon(const gas_reservation& reservation,
        std::int64_t consumed_gas) noexcept override;

private:
    struct account_state
    {
        std::int64_t balance{0};
        std::uint32_t active{0};
    };

    void finalize(const gas_reservation& reservation, std::int64_t actual_gas,
        std::optional<ledger_entry>& emitted);

    using account_cell = cnetboot::framework::concurrency::published_state<account_state>;
    using directory = std::map<std::string, std::shared_ptr<account_cell>, std::less<>>;
    auto account_for(std::string_view id) -> std::shared_ptr<account_cell>;
    cnetboot::framework::concurrency::published_state<directory> accounts_;
    std::atomic<std::uint64_t> sequence_{0};
    ledger_sink sink_;
};

} // namespace cnetboot::framework::saas
