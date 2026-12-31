module cnetboot.billing.domain.settlement;

import std;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.payment;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;

} // namespace

auto plan_settlement(const payment_fact& fact, settlement_view view, std::int64_t now)
    -> std::expected<planned_transition, error_code>
{
    planned_transition plan;
    if (fact.kind == payment_fact_kind::payment_succeeded ||
        fact.kind == payment_fact_kind::subscription_renewed)
    {
        if (view.invoice && view.invoice->status == invoice_status::open)
        {
            auto next_inv = *view.invoice;
            const auto captured = fact.amount.minor > 0 ? fact.amount.minor : next_inv.amount.minor;
            next_inv.captured_minor = captured;
            next_inv.status = invoice_status::paid;
            if (!fact.external_payment_id.empty())
                next_inv.external_payment_id = fact.external_payment_id;

            plan.journal = journal_entry{
                .journal_id = std::format("jrn-{}-{}", next_inv.tenant_id, fact.provider_event_id),
                .tenant_id = next_inv.tenant_id,
                .debit_account = std::format("gateway:{}:clearing", fact.rail_name),
                .credit_account = "revenue:subscription",
                .amount = {.minor = captured, .currency = next_inv.amount.currency},
                .reference = next_inv.invoice_id,
                .created_at_ms = now,
            };
            plan.invoice = next_inv;

            if (view.subscription && view.product)
            {
                auto next_sub = *view.subscription;
                const auto period_ms = static_cast<std::int64_t>(view.product->interval_days) *
                    86'400'000LL;
                next_sub.status = subscription_status::active;
                next_sub.current_period_start_ms = now;
                next_sub.current_period_end_ms = now + period_ms;
                plan.subscription = next_sub;

                if (view.manage_capsule)
                {
                    auto upgraded = view.product->capsule_template;
                    upgraded.tenant_id = next_inv.tenant_id;
                    upgraded.plan = view.product->plan_id;
                    if (view.capsule_version)
                        upgraded.version = *view.capsule_version + 1;
                    plan.capsule = std::move(upgraded);
                }
                if (view.product->included_gas > 0)
                    plan.gas_credit = view.product->included_gas;
            }

            plan.tenant_id = next_inv.tenant_id;
            plan.event = saas::tenant_event{
                .event_type = "billing.invoice.paid",
                .aggregate_type = "invoice",
                .aggregate_id = next_inv.invoice_id,
                .payload_json = std::format(
                    R"({{"invoiceId":"{}","amountMinor":{},"rail":"{}"}})",
                    next_inv.invoice_id,
                    captured,
                    fact.rail_name),
            };
            plan.applied = true;
        }
    }
    else if (fact.kind == payment_fact_kind::refund_succeeded)
    {
        if (!view.invoice)
            return planned_transition{.skip = true};

        auto next_inv = *view.invoice;
        auto refund_amount = fact.amount.minor;
        clawback_policy policy = clawback_policy::immediate_downgrade;

        if (view.refund)
        {
            if (view.refund->invoice_id != fact.invoice_id || view.refund->rail_name != fact.rail_name)
                return std::unexpected{error_code::request_idempotency_conflict};
            if (view.refund->status != refund_status::pending)
                return planned_transition{.skip = true};
            auto next_ref = *view.refund;
            refund_amount = next_ref.amount.minor;
            policy = next_ref.clawback;
            next_ref.status = refund_status::succeeded;
            plan.refund = std::move(next_ref);
            next_inv.pending_refund_minor = std::max<std::int64_t>(
                0,
                next_inv.pending_refund_minor - refund_amount);
        }

        if (refund_amount <= 0 ||
            refund_amount >
                next_inv.captured_minor - next_inv.refunded_minor - next_inv.pending_refund_minor)
            return std::unexpected{error_code::request_idempotency_conflict};

        next_inv.refunded_minor += refund_amount;
        const bool fully_refunded = (next_inv.refunded_minor >= next_inv.captured_minor);
        next_inv.status = fully_refunded ? invoice_status::refunded : invoice_status::partially_refunded;
        plan.invoice = next_inv;

        plan.journal = journal_entry{
            .journal_id = std::format("jrn-ref-{}-{}", next_inv.tenant_id, fact.provider_event_id),
            .tenant_id = next_inv.tenant_id,
            .debit_account = "contra:refund",
            .credit_account = std::format("gateway:{}:clearing", fact.rail_name),
            .amount = {.minor = refund_amount, .currency = next_inv.amount.currency},
            .reference = fact.refund_id.empty() ? next_inv.invoice_id : fact.refund_id,
            .created_at_ms = now,
        };

        if (fully_refunded && policy == clawback_policy::immediate_downgrade)
        {
            if (view.subscription)
            {
                auto next_sub = *view.subscription;
                next_sub.status = subscription_status::canceled;
                plan.subscription = std::move(next_sub);
            }
            if (view.manage_capsule)
            {
                saas::tenant_capsule downgraded{
                    .tenant_id = next_inv.tenant_id,
                    .plan = "free",
                    .allow_thinking = false,
                    .allow_fast_mode = false,
                    .max_concurrent_streams = 1,
                };
                if (view.capsule_version)
                    downgraded.version = *view.capsule_version + 1;
                plan.capsule = std::move(downgraded);
            }
            if (view.product && view.product->included_gas > 0)
            {
                plan.gas_clawback = view.product->included_gas;
            }
        }

        plan.tenant_id = next_inv.tenant_id;
        plan.event = saas::tenant_event{
            .event_type = "billing.refund.succeeded",
            .aggregate_type = "refund",
            .aggregate_id = fact.refund_id,
            .payload_json = std::format(
                R"({{"invoiceId":"{}","refundMinor":{},"fullyRefunded":{}}})",
                next_inv.invoice_id,
                refund_amount,
                fully_refunded ? "true" : "false"),
        };
        plan.applied = true;
    }
    else if (fact.kind == payment_fact_kind::refund_failed)
    {
        if (view.refund && view.refund->status == refund_status::pending)
        {
            auto next_ref = *view.refund;
            next_ref.status = refund_status::failed;
            plan.refund = next_ref;
            if (view.invoice)
            {
                auto next_inv = *view.invoice;
                next_inv.pending_refund_minor = std::max<std::int64_t>(
                    0,
                    next_inv.pending_refund_minor - next_ref.amount.minor);
                plan.invoice = std::move(next_inv);
            }
            plan.applied = true;
        }
    }
    else if (fact.kind == payment_fact_kind::subscription_canceled)
    {
        if (view.subscription)
        {
            auto next_sub = *view.subscription;
            next_sub.status = subscription_status::canceled;
            plan.subscription = std::move(next_sub);
            plan.applied = true;
        }
    }
    if (plan.event)
        plan.event->event_id =
            std::format("billing:{}:{}:{}", fact.rail_name.size(), fact.rail_name, fact.provider_event_id);
    return plan;
}

} // namespace cnetboot::billing
