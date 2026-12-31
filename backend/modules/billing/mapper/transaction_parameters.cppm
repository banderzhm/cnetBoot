export module cnetboot.billing.mapper.transaction_parameters;

import std;
import cnetmod.orm;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.domain.settlement_persistence;

export namespace cnetboot::billing {

[[nodiscard]] inline auto transaction_parameters(const subscription_record& sub, std::int64_t now)
    -> cnetmod::orm::param_context
{
    cnetmod::orm::param_context params;
    params.set("subscriptionId", sub.subscription_id);
    params.set("tenantId", sub.tenant_id);
    params.set("planId", sub.plan_id);
    params.set("status", std::string{to_string(sub.status)});
    params.set("railName", sub.rail_name);
    params.set("currentPeriodStartMs", sub.current_period_start_ms);
    params.set("currentPeriodEndMs", sub.current_period_end_ms);
    params.set("cancelAtPeriodEnd", sub.cancel_at_period_end ? 1 : 0);
    params.set("nowMs", now);
    return params;
}

[[nodiscard]] inline auto transaction_parameters(const invoice_record& inv, std::int64_t now)
    -> cnetmod::orm::param_context
{
    cnetmod::orm::param_context params;
    params.set("invoiceId", inv.invoice_id);
    params.set("tenantId", inv.tenant_id);
    params.set("subscriptionId", inv.subscription_id);
    params.set("planId", inv.plan_id);
    params.set("status", std::string{to_string(inv.status)});
    params.set("amountMinor", inv.amount.minor);
    params.set("capturedMinor", inv.captured_minor);
    params.set("refundedMinor", inv.refunded_minor);
    params.set("pendingRefundMinor", inv.pending_refund_minor);
    params.set("currency", inv.amount.currency);
    params.set("railName", inv.rail_name);
    params.set("externalPaymentId", inv.external_payment_id);
    params.set("idempotencyKey", inv.idempotency_key);
    params.set("nowMs", now);
    params.set("paidMs", inv.status == invoice_status::paid ? now : 0);
    return params;
}

[[nodiscard]] inline auto transaction_parameters(const refund_record& ref, std::int64_t now)
    -> cnetmod::orm::param_context
{
    cnetmod::orm::param_context params;
    params.set("refundId", ref.refund_id);
    params.set("invoiceId", ref.invoice_id);
    params.set("tenantId", ref.tenant_id);
    params.set("status", std::string{to_string(ref.status)});
    params.set("amountMinor", ref.amount.minor);
    params.set("currency", ref.amount.currency);
    params.set("railName", ref.rail_name);
    params.set("externalRefundId", ref.external_refund_id);
    params.set("reason", ref.reason);
    params.set("clawback", std::string{to_string(ref.clawback)});
    params.set("idempotencyKey", ref.idempotency_key);
    params.set("nowMs", now);
    params.set("succeededMs", ref.status == refund_status::succeeded ? now : 0);
    return params;
}

} // namespace cnetboot::billing
