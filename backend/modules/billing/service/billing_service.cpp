module cnetboot.billing.service.billing_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.billing.dto.checkout_dto;
import cnetboot.billing.dto.invoice_dto;
import cnetboot.billing.dto.refund_dto;
import cnetboot.billing.dto.settlement_dto;

namespace cnetboot::billing {

billing_service::billing_service(std::shared_ptr<billing_engine> engine)
    : engine_{std::move(engine)}
{
    if (!engine_)
        throw std::invalid_argument{"Billing engine required"};
}

auto billing_service::checkout(
    const framework::saas::tenant_scope& scope,
    const dto::checkout_request& body) -> result<dto::checkout_response>
{
    if (!body.planId || !body.rail || !body.idempotencyKey)
        co_return std::unexpected{error::request_invalid_argument};
    const auto checkout = co_await engine_->create_subscription_checkout(
        scope,
        *body.planId,
        *body.rail,
        *body.idempotencyKey,
        body.returnUrl.value_or(""));
    if (!checkout)
        co_return std::unexpected{checkout.error()};

    co_return dto::checkout_response{
        .invoiceId = checkout->invoice.invoice_id,
        .subscriptionId = checkout->subscription.subscription_id,
        .rail = checkout->session.rail_name,
        .externalPaymentId = checkout->session.external_payment_id,
        .checkoutUrl = checkout->session.checkout_url,
        .qrCodeUrl = checkout->session.qr_code_url,
    };
}

auto billing_service::refund(const framework::saas::tenant_scope& scope, const dto::refund_request& body)
    -> result<dto::refund_response>
{
    if (!body.invoiceId || !body.amountMinor || !body.idempotencyKey)
        co_return std::unexpected{error::request_invalid_argument};
    const auto refund = co_await engine_->request_refund(
        scope,
        *body.invoiceId,
        *body.amountMinor,
        body.reason.value_or("customer_requested"),
        clawback_policy::immediate_downgrade,
        *body.idempotencyKey);
    if (!refund)
        co_return std::unexpected{refund.error()};

    co_return dto::refund_response{
        .refundId = refund->refund_id,
        .invoiceId = refund->invoice_id,
        .amountMinor = refund->amount.minor,
        .currency = refund->amount.currency,
        .externalRefundId = refund->external_refund_id,
    };
}

auto billing_service::read_invoice(const framework::saas::tenant_scope& scope, std::string_view id)
    -> result<dto::invoice_response>
{
    const auto inv = co_await engine_->get_invoice(scope, id);
    if (!inv)
        co_return std::unexpected{inv.error()};

    co_return dto::invoice_response{
        .invoiceId = inv->invoice_id,
        .subscriptionId = inv->subscription_id,
        .status = std::string{to_string(inv->status)},
        .amountMinor = inv->amount.minor,
        .capturedMinor = inv->captured_minor,
        .refundedMinor = inv->refunded_minor,
        .refundableMinor = inv->refundable_minor(),
        .currency = inv->amount.currency,
        .rail = inv->rail_name,
    };
}

auto billing_service::webhook(std::string_view rail, const header_table& headers, std::string_view body)
    -> result<dto::webhook_ack_response>
{
    const auto settled = co_await engine_->ingest_webhook(rail, headers, body);
    if (!settled)
        co_return std::unexpected{settled.error()};
    co_return dto::webhook_ack_response{.accepted = true, .deduplicated = settled->deduplicated};
}

} // namespace cnetboot::billing
