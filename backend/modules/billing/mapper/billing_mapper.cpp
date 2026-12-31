module cnetboot.billing.mapper.billing_mapper;

import std;
import cnetboot.framework.error;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.mysql;
import cnetboot.framework.time;
import cnetboot.framework.transaction.mysql;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.domain.settlement_persistence;

namespace cnetboot::billing {
using cnetboot::framework::now_ms;

billing_mapper::billing_mapper(
    cnetmod::application::managed_repository<billing_invoice_record> invoices,
    cnetmod::application::managed_repository<billing_subscription_record> subscriptions,
    cnetmod::application::managed_repository<billing_refund_record> refunds,
    cnetmod::application::managed_repository<billing_journal_record> journals,
    cnetmod::application::managed_repository<billing_payment_fact_record> payment_facts) noexcept
    : invoices_{std::move(invoices)},
      subscriptions_{std::move(subscriptions)},
      refunds_{std::move(refunds)},
      journals_{std::move(journals)},
      payment_facts_{std::move(payment_facts)}
{
}

auto billing_mapper::save_invoice(const invoice_record& inv)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms();
    billing_invoice_record row{
        .invoice_id = inv.invoice_id,
        .tenant_id = inv.tenant_id,
        .subscription_id = inv.subscription_id,
        .plan_id = inv.plan_id,
        .status = std::string{to_string(inv.status)},
        .amount_minor = inv.amount.minor,
        .captured_minor = inv.captured_minor,
        .refunded_minor = inv.refunded_minor,
        .pending_refund_minor = inv.pending_refund_minor,
        .currency = inv.amount.currency,
        .rail_name = inv.rail_name,
        .external_payment_id = inv.external_payment_id,
        .idempotency_key = inv.idempotency_key,
        .created_at_ms = now,
        .paid_at_ms = inv.status == invoice_status::paid ? now : 0,
    };
    const auto res = co_await invoices_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::save_subscription(const subscription_record& sub)
    -> cnetmod::task<std::expected<void, std::string>>
{
    billing_subscription_record row{
        .subscription_id = sub.subscription_id,
        .tenant_id = sub.tenant_id,
        .plan_id = sub.plan_id,
        .status = std::string{to_string(sub.status)},
        .rail_name = sub.rail_name,
        .current_period_start_ms = sub.current_period_start_ms,
        .current_period_end_ms = sub.current_period_end_ms,
        .cancel_at_period_end = sub.cancel_at_period_end ? 1 : 0,
        .updated_at_ms = now_ms(),
    };
    const auto res = co_await subscriptions_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::save_refund(const refund_record& ref)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms();
    billing_refund_record row{
        .refund_id = ref.refund_id,
        .invoice_id = ref.invoice_id,
        .tenant_id = ref.tenant_id,
        .status = std::string{to_string(ref.status)},
        .amount_minor = ref.amount.minor,
        .currency = ref.amount.currency,
        .rail_name = ref.rail_name,
        .external_refund_id = ref.external_refund_id,
        .reason = ref.reason,
        .idempotency_key = ref.idempotency_key,
        .created_at_ms = now,
        .settled_at_ms = ref.status == refund_status::succeeded ? now : 0,
    };
    const auto res = co_await refunds_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::append_journal(const journal_entry& entry)
    -> cnetmod::task<std::expected<void, std::string>>
{
    billing_journal_record row{
        .journal_id = entry.journal_id,
        .tenant_id = entry.tenant_id,
        .debit_account = entry.debit_account,
        .credit_account = entry.credit_account,
        .amount_minor = entry.amount.minor,
        .currency = entry.amount.currency,
        .reference = entry.reference,
        .created_at_ms = entry.created_at_ms,
    };
    const auto saved = co_await journals_.save(row);
    if (!saved.ok())
        co_return std::unexpected{saved.error_msg};
    co_return {};
}

auto billing_mapper::record_payment_fact(const payment_fact& fact)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    cnetmod::orm::query_wrapper<billing_payment_fact_record> q;
    q.eq(&billing_payment_fact_record::rail_name, fact.rail_name)
        .eq(&billing_payment_fact_record::provider_event_id, fact.provider_event_id)
        .limit(1);
    const auto existing = co_await payment_facts_.list(q);
    if (!existing.ok())
        co_return std::unexpected{existing.error_msg};
    if (!existing.data.empty())
        co_return false;

    billing_payment_fact_record row{
        .rail_name = fact.rail_name,
        .provider_event_id = fact.provider_event_id,
        .fact_kind = std::string{to_string(fact.kind)},
        .invoice_id = fact.invoice_id,
        .processed_at_ms = fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms(),
    };
    const auto saved = co_await payment_facts_.save(row);
    if (!saved.ok())
    {
        // Primary key race between two instances -> treat duplicate entry as deduplicated.
        if (saved.error_msg.contains("Duplicate") || saved.error_msg.contains("1062"))
            co_return false;
        co_return std::unexpected{saved.error_msg};
    }
    co_return true;
}

} // namespace cnetboot::billing
