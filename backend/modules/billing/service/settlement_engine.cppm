
export module cnetboot.billing.service.settlement_engine;

import std;
import cnetboot.framework.concurrency.distributed_lock;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

export namespace cnetboot::billing {

struct plan_definition
{
    std::string plan_id;
    std::string name;
    int interval_days{30};
    money price{0, "CNY"};
    std::int64_t included_gas{0};
    cnetboot::framework::saas::tenant_capsule capsule_template;
};

enum class subscription_status
{
    trialing,
    active,
    past_due,
    canceled,
    expired,
};

[[nodiscard]] constexpr auto to_string(subscription_status status) noexcept -> std::string_view
{
    switch (status)
    {
    case subscription_status::trialing: return "trialing";
    case subscription_status::active:   return "active";
    case subscription_status::past_due: return "past_due";
    case subscription_status::canceled: return "canceled";
    case subscription_status::expired:  return "expired";
    }
    return "trialing";
}

struct subscription_record
{
    std::string subscription_id;
    std::string tenant_id;
    std::string plan_id;
    subscription_status status{subscription_status::trialing};
    std::string rail_name;
    std::int64_t current_period_start_ms{};
    std::int64_t current_period_end_ms{};
    bool cancel_at_period_end{false};
};

enum class invoice_status
{
    open,
    paid,
    partially_refunded,
    refunded,
    voided,
};

[[nodiscard]] constexpr auto to_string(invoice_status status) noexcept -> std::string_view
{
    switch (status)
    {
    case invoice_status::open:               return "open";
    case invoice_status::paid:               return "paid";
    case invoice_status::partially_refunded: return "partially_refunded";
    case invoice_status::refunded:           return "refunded";
    case invoice_status::voided:             return "voided";
    }
    return "open";
}

struct invoice_record
{
    std::string invoice_id;
    std::string tenant_id;
    std::string subscription_id;
    std::string plan_id;
    invoice_status status{invoice_status::open};
    money amount;
    std::int64_t captured_minor{0};
    std::int64_t refunded_minor{0};
    std::int64_t pending_refund_minor{0};
    std::string rail_name;
    std::string external_payment_id;
    std::string idempotency_key;

    [[nodiscard]] auto refundable_minor() const noexcept -> std::int64_t
    {
        return std::max<std::int64_t>(0, captured_minor - refunded_minor - pending_refund_minor);
    }
};

enum class refund_status
{
    pending,
    succeeded,
    failed,
};

[[nodiscard]] constexpr auto to_string(refund_status status) noexcept -> std::string_view
{
    switch (status)
    {
    case refund_status::pending:   return "pending";
    case refund_status::succeeded: return "succeeded";
    case refund_status::failed:    return "failed";
    }
    return "pending";
}

enum class clawback_policy
{
    immediate_downgrade,
    period_end_downgrade,
    pro_rata_gas_only,
};

struct refund_record
{
    std::string refund_id;
    std::string invoice_id;
    std::string tenant_id;
    refund_status status{refund_status::pending};
    money amount;
    std::string rail_name;
    std::string external_refund_id;
    std::string reason;
    clawback_policy clawback{clawback_policy::immediate_downgrade};
    std::string idempotency_key;
};

struct checkout_result
{
    invoice_record invoice;
    subscription_record subscription;
    checkout_session session;
};

struct settlement_outcome
{
    bool deduplicated{false};
    bool applied{false};
};

using gas_credit_fn = std::function<void(std::string_view tenant_id, std::int64_t amount)>;

/**
 * @brief Durable state snapshot loaded on startup to restore in-memory read cache
 *        and deduplication state across process restarts.
 */
struct billing_snapshot
{
    std::vector<invoice_record> invoices;
    std::vector<subscription_record> subscriptions;
    std::vector<refund_record> refunds;
    std::vector<journal_entry> journals;
    std::vector<std::pair<std::string, std::string>> processed_facts;
};

/// Borrowed immutable input, valid for the synchronous planning call.
struct settlement_view
{
    const invoice_record* invoice{};
    const subscription_record* subscription{};
    const refund_record* refund{};
    const plan_definition* product{};
    bool manage_capsule{};
    std::optional<std::uint64_t> capsule_version;
};

struct planned_transition
{
    bool skip{};
    bool applied{false};
    std::optional<invoice_record> invoice;
    std::optional<subscription_record> subscription;
    std::optional<refund_record> refund;
    std::optional<journal_entry> journal;
    std::optional<cnetboot::framework::saas::tenant_capsule> capsule;
    std::optional<cnetboot::framework::saas::tenant_event> event;
    std::string tenant_id;
    std::int64_t gas_credit{0};
    std::int64_t gas_clawback{0};
};

[[nodiscard]] auto plan_settlement(const payment_fact&, settlement_view, std::int64_t now)
    -> std::expected<planned_transition, cnetboot::framework::error::error_code>;

/**
 * @brief Atomic settlement write bundle committed inside a single database
 *        transaction (payment fact dedup + invoice/subscription/refund/journal
 *        + tenant capsule + transactional outbox).
 */
struct settlement_commit_bundle
{
    payment_fact fact;
    bool applied{false};
    std::optional<invoice_record> invoice;
    std::optional<subscription_record> subscription;
    std::optional<refund_record> refund;
    std::optional<journal_entry> journal;
    std::optional<cnetboot::framework::saas::tenant_capsule> capsule;
    std::optional<cnetboot::framework::outbox::outbox_event> outbox;
    std::shared_ptr<cnetboot::framework::transaction::transaction_report> outcome;
};

/**
 * @brief Async persistence sink executed inside a unit-of-work transaction boundary
 *        before in-memory caches are updated.
 */
struct settlement_persistence_sink
{
    cnetboot::framework::transaction::transaction_backend* transaction{};
    std::function<cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>(
        const invoice_record&, const subscription_record&, const checkout_session&)> commit_checkout;
    std::function<cnetmod::task<std::expected<std::optional<checkout_session>, cnetboot::framework::error::error_code>>(
        const invoice_record&, std::string_view, bool)> begin_checkout;
    std::function<cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>(
        const refund_record&, const invoice_record&)> reserve_refund;
    std::function<cnetmod::task<std::expected<void, std::string>>(const refund_record&)> attach_receipt;
    std::function<cnetmod::task<std::expected<std::optional<refund_record>, std::string>>(
        std::string_view, std::string_view)> refund_by_key;

    /// Optional single-connection atomic DB transaction commit (preferred in production).
    /// Returns true if newly committed, false if already deduplicated in DB.
    std::function<cnetmod::task<std::expected<bool, std::string>>(
        const settlement_commit_bundle&)> commit_atomic;

    std::function<cnetmod::task<std::expected<void, std::string>>(const invoice_record&)> save_invoice;
    std::function<cnetmod::task<std::expected<void, std::string>>(const subscription_record&)> save_subscription;
    std::function<cnetmod::task<std::expected<void, std::string>>(const refund_record&)> save_refund;
    std::function<cnetmod::task<std::expected<void, std::string>>(const journal_entry&)> append_journal;
    std::function<cnetmod::task<std::expected<void, std::string>>(
        const cnetboot::framework::saas::tenant_capsule&)> save_capsule;
    /// Durable cross-instance fact deduplication: returns true if newly inserted, false if duplicate.
    std::function<cnetmod::task<std::expected<bool, std::string>>(const payment_fact&)> record_payment_fact;
    /// Durable transactional outbox append executed in the same transaction boundary.
    std::function<cnetmod::task<std::expected<std::int64_t, std::string>>(
        cnetboot::framework::outbox::outbox_event)> append_outbox;

    std::function<cnetmod::task<std::expected<std::optional<std::string>, std::string>>(
        std::string_view, std::string_view)> checkout_invoice_id;

    // Optional single-snapshot replay for database-backed checkouts.
    std::function<cnetmod::task<std::expected<std::optional<checkout_result>, cnetboot::framework::error::error_code>>(
        std::string_view, std::string_view, std::string_view)> lookup_checkout;

    /// Cache-aside DB fallback loaders used when bounded startup hydration does not
    /// contain a historical invoice (e.g. paid invoice refunded after restart).
    std::function<cnetmod::task<std::expected<std::optional<invoice_record>, std::string>>(
        std::string_view)> load_invoice;
    std::function<cnetmod::task<std::expected<std::optional<subscription_record>, std::string>>(
        std::string_view)> load_subscription;
    std::function<cnetmod::task<std::expected<std::optional<refund_record>, std::string>>(
        std::string_view)> load_refund;
};

/**
 * @brief Platform-owned billing, subscription, guarded refund, and push/pull settlement engine.
 */
class billing_engine
{
public:
    billing_engine(payment_rail_registry& rails,
        cnetboot::framework::saas::tenant_capsule_store* capsules = nullptr,
        gas_credit_fn gas_creditor = {},
        cnetboot::framework::saas::event_spine* events = nullptr,
        std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks = {});

    void set_persistence_sink(settlement_persistence_sink sink);
    void set_gas_clawback(gas_credit_fn clawback) noexcept;
    void hydrate(const billing_snapshot& snapshot);
    // Per-instance maintenance, independent of the distributed reconciliation job.
    void trim_cache(std::size_t history_limit = 10000, std::size_t fact_limit = 2048);
    [[nodiscard]] auto cache_metrics() const -> std::string;
    void register_plan(plan_definition plan);

    [[nodiscard]] auto create_subscription_checkout(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view plan_id, std::string_view rail_name,
        std::string idempotency_key, std::string return_url)
        -> cnetmod::task<std::expected<checkout_result,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto request_refund(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id, std::int64_t amount_minor,
        std::string reason, clawback_policy clawback, std::string idempotency_key)
        -> cnetmod::task<std::expected<refund_record,
            cnetboot::framework::error::error_code>>;

    /// Unified idempotent settlement entrypoint for both push webhooks and pull reconcilers.
    [[nodiscard]] auto ingest_fact(const payment_fact& fact)
        -> cnetmod::task<std::expected<settlement_outcome,
            cnetboot::framework::error::error_code>>;

    /// Active pull reconciler: queries open invoices on their rails and settles confirmed facts.
    [[nodiscard]] auto reconcile_open_invoices(std::stop_token stop = {}) -> cnetmod::task<std::size_t>;

    [[nodiscard]] auto find_invoice(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id) const
        -> std::expected<invoice_record, cnetboot::framework::error::error_code>;

    /// Async reads use the configured store for cross-instance visibility. find_invoice reads local state.
    [[nodiscard]] auto get_invoice(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view invoice_id)
        -> cnetmod::task<std::expected<invoice_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto find_subscription(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view subscription_id) const
        -> std::expected<subscription_record, cnetboot::framework::error::error_code>;

    /// Async reads use the configured store for cross-instance visibility. find_subscription reads local state.
    [[nodiscard]] auto get_subscription(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view subscription_id)
        -> cnetmod::task<std::expected<subscription_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto ledger() const noexcept -> const billing_ledger& { return ledger_; }

private:
    /// Load a missing invoice and subscription for checkout replay or local refunds.
    [[nodiscard]] auto hydrate_invoice(std::string_view invoice_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks_;
    auto settle_locked(const payment_fact&, std::stop_token, bool local_receipt = false)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;
    auto refund_locked(const cnetboot::framework::saas::tenant_scope&, std::string_view,
        std::int64_t, std::string, clawback_policy, std::string, std::stop_token)
        -> cnetmod::task<std::expected<refund_record, cnetboot::framework::error::error_code>>;
    payment_rail_registry* rails_;
    cnetboot::framework::saas::tenant_capsule_store* capsules_{nullptr};
    gas_credit_fn gas_creditor_;
    gas_credit_fn gas_clawback_;
    cnetboot::framework::saas::event_spine* events_{nullptr};
    settlement_persistence_sink sink_;
    billing_ledger ledger_;

    mutable std::shared_mutex mutex_;
    using checkout_key = std::pair<std::string, std::string>;
    std::set<checkout_key> opening_, unresolved_;
    std::map<checkout_key, std::pair<std::string, checkout_session>> local_sessions_;

    std::map<std::string, plan_definition, std::less<>> plans_;
    std::map<std::string, subscription_record, std::less<>> subscriptions_;
    std::map<std::string, invoice_record, std::less<>> invoices_;
    std::map<std::pair<std::string, std::string>, std::string, std::less<>> invoice_idem_;
    std::map<std::string, refund_record, std::less<>> refunds_;
    std::map<std::pair<std::string, std::string>, std::string, std::less<>> refund_idem_;
    std::set<std::pair<std::string, std::string>, std::less<>> processed_facts_;
    std::multiset<std::string, std::less<>> pinned_;
    struct invoice_pin {
        billing_engine& engine;
        std::multiset<std::string, std::less<>>::iterator position;
        invoice_pin(billing_engine& owner, std::string_view id);
        ~invoice_pin();
        invoice_pin(const invoice_pin&) = delete;
    };
    std::uint64_t evictions_{};
    auto commit_transition(const payment_fact&, planned_transition&)
        -> cnetmod::task<std::expected<settlement_outcome, cnetboot::framework::error::error_code>>;
};

} // namespace cnetboot::billing
