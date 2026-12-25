module;

#include <cnetmod/json_codec.hpp>

module cnetboot.billing.controller.billing_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.response;
import cnetboot.framework.web.validation;

namespace cnetboot::billing {
namespace detail {

struct checkout_body
{
    std::optional<std::string> planId;
    std::optional<std::string> rail;
    std::optional<std::string> idempotencyKey;
    std::optional<std::string> returnUrl;
};

struct refund_body
{
    std::optional<std::string> invoiceId;
    std::optional<std::int64_t> amountMinor;
    std::optional<std::string> reason;
    std::optional<std::string> idempotencyKey;
};

} // namespace detail

namespace {

using detail::checkout_body;
using detail::refund_body;
using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

[[nodiscard]] auto invoice_status_str(invoice_status s) noexcept -> std::string_view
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

} // namespace

void declare_billing_routes(cnetmod::http::router& routes,
    billing_route_context context)
{
    if (!context.capsules || !context.rails || !context.engine)
        return;

    web::api_router api{routes, context.openapi, context.capsules};

    api.post<checkout_body>({
            .path = "/api/v1/billing/checkout",
            .summary = "Create subscription invoice checkout on alipay, wechat_pay, or stripe",
            .operation_id = "createBillingCheckout",
            .tag = "billing",
            .permission = "billing:checkout:create",
            .success_status = 201,
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const checkout_body& body) -> cnetmod::task<web::api_result>
        {
            web::validator v;
            v.required("planId", body.planId.value_or(""))
                .required("rail", body.rail.value_or(""))
                .required("idempotencyKey", body.idempotencyKey.value_or(""));
            if (!v.finish())
                co_return std::unexpected{error_code::request_invalid_argument};

            const auto result = co_await engine->create_subscription_checkout(
                scope, *body.planId, *body.rail, *body.idempotencyKey,
                body.returnUrl.value_or(""));
            if (!result)
                co_return std::unexpected{result.error()};

            co_return cnetmod::json::object({
                {"invoiceId", result->invoice.invoice_id},
                {"subscriptionId", result->subscription.subscription_id},
                {"rail", result->session.rail_name},
                {"externalPaymentId", result->session.external_payment_id},
                {"checkoutUrl", result->session.checkout_url},
                {"qrCodeUrl", result->session.qr_code_url},
            });
        })
        .post<refund_body>({
            .path = "/api/v1/billing/refunds",
            .summary = "Request guarded partial or full refund on a paid invoice",
            .operation_id = "createBillingRefund",
            .tag = "billing",
            .permission = "billing:refund:create",
            .success_status = 201,
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const refund_body& body) -> cnetmod::task<web::api_result>
        {
            if (!body.amountMinor)
                co_return std::unexpected{error_code::request_invalid_argument};
            web::validator v;
            v.required("invoiceId", body.invoiceId.value_or(""))
                .required("idempotencyKey", body.idempotencyKey.value_or(""))
                .range("amountMinor", *body.amountMinor, 1, 100'000'000'000LL);
            if (!v.finish())
                co_return std::unexpected{error_code::request_invalid_argument};

            const auto refund = co_await engine->request_refund(
                scope, *body.invoiceId, *body.amountMinor,
                body.reason.value_or("customer_requested"),
                clawback_policy::immediate_downgrade,
                *body.idempotencyKey);
            if (!refund)
                co_return std::unexpected{refund.error()};

            co_return cnetmod::json::object({
                {"refundId", refund->refund_id},
                {"invoiceId", refund->invoice_id},
                {"amountMinor", refund->amount.minor},
                {"currency", refund->amount.currency},
                {"externalRefundId", refund->external_refund_id},
            });
        })
        .get({
            .path = "/api/v1/billing/invoices/:id",
            .summary = "Query tenant invoice status and remaining refundable amount",
            .operation_id = "getBillingInvoice",
            .tag = "billing",
            .permission = "billing:invoice:read",
        },
        [engine = context.engine](const saas::tenant_scope& scope,
            const cnetmod::http::request_context& req) -> cnetmod::task<web::api_result>
        {
            const auto inv = engine->find_invoice(scope, req.param("id"));
            if (!inv)
                co_return std::unexpected{inv.error()};

            co_return cnetmod::json::object({
                {"invoiceId", inv->invoice_id},
                {"subscriptionId", inv->subscription_id},
                {"status", std::string{invoice_status_str(inv->status)}},
                {"amountMinor", inv->amount.minor},
                {"capturedMinor", inv->captured_minor},
                {"refundedMinor", inv->refunded_minor},
                {"refundableMinor", inv->refundable_minor()},
                {"currency", inv->amount.currency},
                {"rail", inv->rail_name},
            });
        })
        .raw_post({
            .path = "/api/v1/billing/webhooks/:rail",
            .summary = "Receive signed provider webhook (alipay, wechat_pay, stripe)",
            .operation_id = "ingestPaymentWebhook",
            .tag = "billing",
            .is_anonymous = true,
        },
        [rails = context.rails, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto rail = rails->find(req.param("rail"));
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

            web::respond_document(req, cnetmod::json::object({
                {"accepted", true},
                {"deduplicated", settled->deduplicated},
                {"applied", settled->applied},
            }));
        });
}

} // namespace cnetboot::billing
