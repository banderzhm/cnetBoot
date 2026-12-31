module cnetboot.billing.controller.refund_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.settlement_engine;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.dto.refund_dto;
import cnetboot.billing.domain.money_ledger;

namespace cnetboot::billing {

namespace web = cnetboot::framework::web;
namespace saas = cnetboot::framework::saas;

namespace {

auto refund(billing_engine& service, const saas::tenant_scope& scope, const dto::refund_request& body)
    -> cnetmod::task<web::typed_api_result<dto::refund_response>>
{
    const auto refund = co_await service.request_refund(
        scope, *body.invoiceId, *body.amountMinor,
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

} // namespace

void bind_refund(cnetboot::framework::web::service_api<billing_engine>& api)
{
    api.post<&refund>({
            .path = "/api/v1/billing/refunds",
            .summary = "Request guarded partial or full refund on a paid invoice",
            .operation_id = "createBillingRefund",
            .tag = "billing",
            .permission = "billing:refund:create",
            .success_status = 201,
        });
}

} // namespace cnetboot::billing
