export module cnetboot.billing.domain.settlement;

import std;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
export import cnetboot.billing.domain.payment;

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
        case subscription_status::trialing:
            return "trialing";
        case subscription_status::active:
            return "active";
        case subscription_status::past_due:
            return "past_due";
        case subscription_status::canceled:
            return "canceled";
        case subscription_status::expired:
            return "expired";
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
        case invoice_status::open:
            return "open";
        case invoice_status::paid:
            return "paid";
        case invoice_status::partially_refunded:
            return "partially_refunded";
        case invoice_status::refunded:
            return "refunded";
        case invoice_status::voided:
            return "voided";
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
        case refund_status::pending:
            return "pending";
        case refund_status::succeeded:
            return "succeeded";
        case refund_status::failed:
            return "failed";
    }
    return "pending";
}

enum class clawback_policy
{
    immediate_downgrade,
    period_end_downgrade,
    pro_rata_gas_only,
};

[[nodiscard]] constexpr auto to_string(clawback_policy p) noexcept -> std::string_view
{
    switch (p)
    {
        case clawback_policy::period_end_downgrade:
            return "period_end_downgrade";
        case clawback_policy::pro_rata_gas_only:
            return "pro_rata_gas_only";
        case clawback_policy::immediate_downgrade:
            return "immediate_downgrade";
    }
    return "immediate_downgrade";
}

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

} // namespace cnetboot::billing
