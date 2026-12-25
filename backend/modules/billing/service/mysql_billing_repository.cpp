
module cnetboot.billing.service.mysql_repository;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.service.settlement_engine;

namespace cnetboot::billing {
namespace {

[[nodiscard]] auto now_ms_clock() noexcept -> std::int64_t
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

[[nodiscard]] auto invoice_status_str(invoice_status s) noexcept -> std::string
{
    switch (s)
    {
    case invoice_status::open:               return "open";
    case invoice_status::paid:               return "paid";
    case invoice_status::partially_refunded: return "partially_refunded";
    case invoice_status::refunded:           return "refunded";
    case invoice_status::voided:             return "voided";
    }
    return "open";
}

[[nodiscard]] auto sub_status_str(subscription_status s) noexcept -> std::string
{
    switch (s)
    {
    case subscription_status::trialing: return "trialing";
    case subscription_status::active:   return "active";
    case subscription_status::past_due: return "past_due";
    case subscription_status::canceled: return "canceled";
    case subscription_status::expired:  return "expired";
    }
    return "trialing";
}

[[nodiscard]] auto refund_status_str(refund_status s) noexcept -> std::string
{
    switch (s)
    {
    case refund_status::pending:   return "pending";
    case refund_status::succeeded: return "succeeded";
    case refund_status::failed:    return "failed";
    }
    return "pending";
}

} // namespace

mysql_billing_repository::mysql_billing_repository(
    cnetmod::application::managed_repository<billing_invoice_record> invoices,
    cnetmod::application::managed_repository<billing_subscription_record> subscriptions,
    cnetmod::application::managed_repository<billing_refund_record> refunds,
    cnetmod::application::managed_repository<billing_journal_record> journals) noexcept
    : invoices_{std::move(invoices)},
      subscriptions_{std::move(subscriptions)},
      refunds_{std::move(refunds)},
      journals_{std::move(journals)}
{
}

auto mysql_billing_repository::save_invoice(const invoice_record& inv)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms_clock();
    billing_invoice_record row{
        .invoice_id = inv.invoice_id,
        .tenant_id = inv.tenant_id,
        .subscription_id = inv.subscription_id,
        .plan_id = inv.plan_id,
        .status = invoice_status_str(inv.status),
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

auto mysql_billing_repository::save_subscription(const subscription_record& sub)
    -> cnetmod::task<std::expected<void, std::string>>
{
    billing_subscription_record row{
        .subscription_id = sub.subscription_id,
        .tenant_id = sub.tenant_id,
        .plan_id = sub.plan_id,
        .status = sub_status_str(sub.status),
        .rail_name = sub.rail_name,
        .current_period_start_ms = sub.current_period_start_ms,
        .current_period_end_ms = sub.current_period_end_ms,
        .cancel_at_period_end = sub.cancel_at_period_end ? 1 : 0,
        .updated_at_ms = now_ms_clock(),
    };
    const auto res = co_await subscriptions_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto mysql_billing_repository::save_refund(const refund_record& ref)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms_clock();
    billing_refund_record row{
        .refund_id = ref.refund_id,
        .invoice_id = ref.invoice_id,
        .tenant_id = ref.tenant_id,
        .status = refund_status_str(ref.status),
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

auto mysql_billing_repository::append_journal(const journal_entry& entry)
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

} // namespace cnetboot::billing
