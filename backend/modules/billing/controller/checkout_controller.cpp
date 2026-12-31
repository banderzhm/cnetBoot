module cnetboot.billing.controller.checkout_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.settlement_engine;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.dto.checkout_dto;
import cnetboot.billing.domain.money_ledger;

namespace cnetboot::billing {

namespace web = cnetboot::framework::web;
namespace saas = cnetboot::framework::saas;

namespace {

auto checkout(billing_engine& service, const saas::tenant_scope& scope, const dto::checkout_request& body)
    -> cnetmod::task<web::typed_api_result<dto::checkout_response>>
{
    const auto result = co_await service.create_subscription_checkout(
        scope, *body.planId, *body.rail, *body.idempotencyKey,
        body.returnUrl.value_or(""));
    if (!result)
        co_return std::unexpected{result.error()};

    co_return dto::checkout_response{
        .invoiceId = result->invoice.invoice_id,
        .subscriptionId = result->subscription.subscription_id,
        .rail = result->session.rail_name,
        .externalPaymentId = result->session.external_payment_id,
        .checkoutUrl = result->session.checkout_url,
        .qrCodeUrl = result->session.qr_code_url,
    };
}

} // namespace

void bind_checkout(cnetboot::framework::web::service_api<billing_engine>& api)
{
    api.post<&checkout>({
            .path = "/api/v1/billing/checkout",
            .summary = "Create subscription invoice checkout on alipay, wechat_pay, or stripe",
            .operation_id = "createBillingCheckout",
            .tag = "billing",
            .permission = "billing:checkout:create",
            .success_status = 201,
        });
}

} // namespace cnetboot::billing
