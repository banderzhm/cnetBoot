module;

#include <cnetmod/json_codec.hpp>

module cnetboot.billing.controller.billing_routes;

import std;
import cnetboot.framework.web.openapi;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.dto;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.response;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

} // namespace

void declare_billing_routes(cnetmod::http::router& routes,
    billing_route_context context)
{
    if (context.mode == web::route_mode::live && (!context.capsules || !context.rails || !context.engine))
        return;

    web::api_router api{routes, context.openapi, context.capsules};

    api.post<dto::checkout_request>({
            .path = "/api/v1/billing/checkout",
            .summary = "Create subscription invoice checkout on alipay, wechat_pay, or stripe",
            .operation_id = "createBillingCheckout",
            .tag = "billing",
            .permission = "billing:checkout:create",
            .success_status = 201,
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const dto::checkout_request& body)
            -> cnetmod::task<web::typed_api_result<dto::checkout_response>>
        {
            const auto result = co_await engine->create_subscription_checkout(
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
        })
        .post<dto::refund_request>({
            .path = "/api/v1/billing/refunds",
            .summary = "Request guarded partial or full refund on a paid invoice",
            .operation_id = "createBillingRefund",
            .tag = "billing",
            .permission = "billing:refund:create",
            .success_status = 201,
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const dto::refund_request& body)
            -> cnetmod::task<web::typed_api_result<dto::refund_response>>
        {
            const auto refund = co_await engine->request_refund(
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
        })
        .get({
            .path = "/api/v1/billing/invoices/:id",
            .summary = "Query tenant invoice status and remaining refundable amount",
            .operation_id = "getBillingInvoice",
            .tag = "billing",
            .permission = "billing:invoice:read",
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const cnetmod::http::request_context& req)
            -> cnetmod::task<web::typed_api_result<dto::invoice_response>>
        {
            const auto inv = co_await engine->get_invoice(scope, web::route_parameter(req, "id"));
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
        })
        .raw_post<void, dto::webhook_ack_response>({
            .path = "/api/v1/billing/webhooks/:rail",
            .summary = "Receive signed provider webhook (alipay, wechat_pay, stripe)",
            .operation_id = "ingestPaymentWebhook",
            .tag = "billing",
            .is_anonymous = true,
            .external_callback = true,
        },
        [rails = context.rails, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto rail = rails->find(web::route_parameter(req, "rail"));
            if (!rail) { web::respond_error(req, error_code::request_not_found); co_return; }

            header_table headers;
            for (const auto key : {"Stripe-Signature", "X-Alipay-Signature",
                     "Wechatpay-Signature", "Wechatpay-Timestamp", "Wechatpay-Nonce"})
            {
                if (const auto val = req.get_header(key); !val.empty())
                    headers.emplace(key, std::string{val});
            }

            const auto fact = rail->verify_and_parse_webhook(headers, co_await req.read_full_body());
            if (!fact) { web::respond_error(req, fact.error()); co_return; }

            const auto settled = co_await engine->ingest_fact(*fact);
            if (!settled) { web::respond_error(req, settled.error()); co_return; }

            web::respond_json(req, dto::webhook_ack_response{
                .accepted = true,
                .deduplicated = settled->deduplicated,
                .applied = settled->applied,
            });
        });
}

} // namespace cnetboot::billing
