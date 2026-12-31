export module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetboot.framework.concurrency.distributed_lock;
import cnetmod.coro.task;
import cnetboot.framework.error;
export import cnetboot.billing.mapper.settlement_mapper;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

export namespace cnetboot::billing {

using gas_credit_fn = std::function<void(std::string_view tenant_id, std::int64_t amount)>;

/**
 * @brief Platform-owned billing, subscription, guarded refund, and push/pull settlement engine.
 */
class billing_engine
{
public:
    billing_engine(
        payment_rail_registry& rails,
        cnetboot::framework::saas::tenant_capsule_store* capsules = nullptr,
        gas_credit_fn gas_creditor = {},
        cnetboot::framework::saas::event_spine* events = nullptr,
        std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks = {});

    void set_persistence_sink(settlement_mapper sink);
    void set_gas_clawback(gas_credit_fn clawback) noexcept;
    auto hydrate(const billing_snapshot& snapshot) -> cnetmod::task<void>;
    // Per-instance maintenance, independent of the distributed reconciliation job.
    auto trim_cache(std::size_t history_limit = 10000, std::size_t fact_limit = 2048)
        -> cnetmod::task<void>;
    [[nodiscard]] auto cache_metrics() const -> std::string;
    void register_plan(plan_definition plan);

    [[nodiscard]] auto create_subscription_checkout(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view plan_id,
        std::string_view rail_name,
        std::string idempotency_key,
        std::string return_url)
        -> cnetmod::task<std::expected<checkout_result, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto request_refund(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id,
        std::int64_t amount_minor,
        std::string reason,
        clawback_policy clawback,
        std::string idempotency_key)
        -> cnetmod::task<std::expected<refund_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto ingest_webhook(
        std::string_view rail,
        const header_table& headers,
        std::string_view body)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;

    /// Unified idempotent settlement entrypoint for both push webhooks and pull reconcilers.
    [[nodiscard]] auto ingest_fact(const payment_fact& fact)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;

    /// Active pull reconciler: queries open invoices on their rails and settles confirmed facts.
    [[nodiscard]] auto reconcile_open_invoices(std::stop_token stop = {}) -> cnetmod::task<std::size_t>;

    [[nodiscard]] auto find_invoice(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id) const
        -> cnetmod::task<std::expected<invoice_record, cnetboot::framework::error::error_code>>;

    /// Async reads use the configured store for cross-instance visibility. find_invoice reads local state.
    [[nodiscard]] auto get_invoice(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id)
        -> cnetmod::task<std::expected<invoice_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto find_subscription(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view subscription_id) const
        -> cnetmod::task<std::expected<subscription_record, cnetboot::framework::error::error_code>>;

    /// Async reads use the configured store for cross-instance visibility. find_subscription reads local state.
    [[nodiscard]] auto get_subscription(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view subscription_id)
        -> cnetmod::task<std::expected<subscription_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto ledger_snapshot() const -> cnetmod::task<billing_ledger>;

private:
    /// Load a missing invoice and subscription for checkout replay or local refunds.
    [[nodiscard]] auto hydrate_invoice(std::string_view invoice_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks_;
    auto settle_locked(const payment_fact&, std::stop_token, bool local_receipt = false)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;
    auto refund_locked(
        const cnetboot::framework::saas::tenant_scope&,
        std::string_view,
        std::int64_t,
        std::string,
        clawback_policy,
        std::string,
        std::stop_token)
        -> cnetmod::task<std::expected<refund_record, cnetboot::framework::error::error_code>>;
    payment_rail_registry* rails_;
    cnetboot::framework::saas::tenant_capsule_store* capsules_{nullptr};
    gas_credit_fn gas_creditor_;
    gas_credit_fn gas_clawback_;
    cnetboot::framework::saas::event_spine* events_{nullptr};
    settlement_mapper sink_;
    billing_ledger ledger_;

    mutable cnetmod::async_shared_mutex state_;
    // Synchronous scrapes never enter the coroutine wait queue.
    struct cache_stats
    {
        std::atomic_size_t invoices{}, subscriptions{}, refunds{}, events{}, unresolved{};
        std::atomic_uint64_t evictions{};
    } stats_;
    struct cache_write
    {
        billing_engine& owner;
        cnetmod::async_unique_lock_guard guard;
        explicit cache_write(billing_engine& engine) noexcept
            : owner(engine),
              guard(engine.state_, std::adopt_lock)
        {}
        ~cache_write();
    };
    using checkout_key = std::pair<std::string, std::string>;
    // Stable map nodes let a coroutine release its reservation even on unwinding.
    enum class checkout_phase
    {
        idle,
        active,
        uncertain
    };
    std::map<checkout_key, std::atomic<checkout_phase>> checkouts_;
    std::size_t sweep_at_{64};
    std::map<checkout_key, std::pair<std::string, checkout_session>> local_sessions_;

    using plan_table = std::map<std::string, plan_definition, std::less<>>;
    std::shared_ptr<const plan_table> plans_{std::make_shared<const plan_table>()};
    std::map<std::string, subscription_record, std::less<>> subscriptions_;
    std::map<std::string, invoice_record, std::less<>> invoices_;
    std::map<std::pair<std::string, std::string>, std::string, std::less<>> invoice_idem_;
    std::map<std::string, refund_record, std::less<>> refunds_;
    std::map<std::pair<std::string, std::string>, std::string, std::less<>> refund_idem_;
    std::set<std::pair<std::string, std::string>, std::less<>> processed_facts_;
    std::map<std::string, std::atomic_size_t, std::less<>> pinned_;
    std::uint64_t evictions_{};
    auto commit_transition(const payment_fact&, planned_transition&)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;
};

} // namespace cnetboot::billing
