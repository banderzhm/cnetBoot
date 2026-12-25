
module;

#include <cnetmod/json_codec.hpp>

module cnetboot.billing.controller.billing_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.authorization;
import cnetboot.framework.tenant;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.validation;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
namespace billing = cnetboot::billing;
using web::anonymous;
using web::respond_document;
using web::respond_error;
using web::validator;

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

[[nodiscard]] auto invoice_status_str(billing::invoice_status s) noexcept -> std::string_view
{
    switch (s)
    {
    case billing::invoice_status::open:               return "open";
    case billing::invoice_status::paid:               return "paid";
    case billing::invoice_status::partially_refunded: return "partially_refunded";
    case billing::invoice_status::refunded:           return "refunded";
    case billing::invoice_status::voided:             return "voided";
    }
    return "open";
}

[[nodiscard]] auto resolve_tenant(const cnetmod::http::request_context& req,
    const saas::tenant_capsule_store& store) -> std::expected<saas::tenant_scope, error_code>
{
    const auto id = cnetboot::framework::tenant::current_tenant(req);
    if (auto issued = saas::tenant_scope_issuer::issue_from_store(store, id))
        return std::move(*issued);
    return std::unexpected{error_code::tenant_invalid};
}

} // namespace

void declare_billing_routes(cnetmod::http::router& routes,
    billing_route_context context)
{
    if (context.openapi)
    {
        context.openapi
            ->add_operation({
                .method = "POST",
                .path = "/api/v1/billing/checkout",
                .summary = "Create subscription invoice checkout on alipay, wechat_pay, or stripe",
                .operation_id = "createBillingCheckout",
                .tags = {"billing"},
                .permission = "billing:checkout:create",
                .success_status = 201,
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/billing/refunds",
                .summary = "Request guarded partial or full refund on a paid invoice",
                .operation_id = "createBillingRefund",
                .tags = {"billing"},
                .permission = "billing:refund:create",
                .success_status = 201,
            })
            .add_operation({
                .method = "GET",
                .path = "/api/v1/billing/invoices/{id}",
                .summary = "Query tenant invoice status and remaining refundable amount",
                .operation_id = "getBillingInvoice",
                .tags = {"billing"},
                .permission = "billing:invoice:read",
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/billing/webhooks/{rail}",
                .summary = "Receive signed provider webhook (alipay, wechat_pay, stripe)",
                .operation_id = "ingestPaymentWebhook",
                .tags = {"billing"},
                .requires_auth = false,
            });
    }

    if (!context.capsules || !context.rails || !context.engine)
        return;

    routes.post(
        "/api/v1/billing/checkout",
        [capsules = context.capsules, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto scope = resolve_tenant(req, *capsules);
            if (!scope) { respond_error(req, scope.error()); co_return; }

            const auto body = cnetmod::json::parse_lenient<checkout_body>(
                co_await req.read_full_body());
            if (!body) { respond_error(req, error_code::request_invalid_argument); co_return; }

            validator v;
            v.required("planId", body->planId.value_or(""))
                .required("rail", body->rail.value_or(""))
                .required("idempotencyKey", body->idempotencyKey.value_or(""));
            if (!v.finish()) { respond_error(req, error_code::request_invalid_argument); co_return; }

            const auto result = co_await engine->create_subscription_checkout(
                *scope, *body->planId, *body->rail, *body->idempotencyKey,
                body->returnUrl.value_or(""));
            if (!result) { respond_error(req, result.error()); co_return; }

            respond_document(req, cnetmod::json::object({
                {"invoiceId", result->invoice.invoice_id},
                {"subscriptionId", result->subscription.subscription_id},
                {"rail", result->session.rail_name},
                {"externalPaymentId", result->session.external_payment_id},
                {"checkoutUrl", result->session.checkout_url},
                {"qrCodeUrl", result->session.qr_code_url},
            }));
            co_return;
        },
        cnetboot::security::requires_permission("billing:checkout:create"));

    routes.post(
        "/api/v1/billing/refunds",
        [capsules = context.capsules, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto scope = resolve_tenant(req, *capsules);
            if (!scope) { respond_error(req, scope.error()); co_return; }

            const auto body = cnetmod::json::parse_lenient<refund_body>(
                co_await req.read_full_body());
            if (!body || !body->amountMinor)
            {
                respond_error(req, error_code::request_invalid_argument);
                co_return;
            }
            validator v;
            v.required("invoiceId", body->invoiceId.value_or(""))
                .required("idempotencyKey", body->idempotencyKey.value_or(""))
                .range("amountMinor", *body->amountMinor, 1, 100'000'000'000LL);
            if (!v.finish()) { respond_error(req, error_code::request_invalid_argument); co_return; }

            const auto refund = co_await engine->request_refund(
                *scope, *body->invoiceId, *body->amountMinor,
                body->reason.value_or("customer_requested"),
                billing::clawback_policy::immediate_downgrade,
                *body->idempotencyKey);
            if (!refund) { respond_error(req, refund.error()); co_return; }

            respond_document(req, cnetmod::json::object({
                {"refundId", refund->refund_id},
                {"invoiceId", refund->invoice_id},
                {"amountMinor", refund->amount.minor},
                {"currency", refund->amount.currency},
                {"externalRefundId", refund->external_refund_id},
            }));
            co_return;
        },
        cnetboot::security::requires_permission("billing:refund:create"));

    routes.get(
        "/api/v1/billing/invoices/:id",
        [capsules = context.capsules, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto scope = resolve_tenant(req, *capsules);
            if (!scope) { respond_error(req, scope.error()); co_return; }

            const auto inv = engine->find_invoice(*scope, req.param("id"));
            if (!inv) { respond_error(req, inv.error()); co_return; }

            respond_document(req, cnetmod::json::object({
                {"invoiceId", inv->invoice_id},
                {"subscriptionId", inv->subscription_id},
                {"status", std::string{invoice_status_str(inv->status)}},
                {"amountMinor", inv->amount.minor},
                {"capturedMinor", inv->captured_minor},
                {"refundedMinor", inv->refunded_minor},
                {"refundableMinor", inv->refundable_minor()},
                {"currency", inv->amount.currency},
                {"rail", inv->rail_name},
            }));
            co_return;
        },
        cnetboot::security::requires_permission("billing:invoice:read"));

    routes.post(
        "/api/v1/billing/webhooks/:rail",
        [rails = context.rails, engine = context.engine](
            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto rail = rails->find(req.param("rail"));
            if (!rail) { respond_error(req, error_code::request_not_found); co_return; }

            billing::header_table headers;
            for (const auto key : {"Stripe-Signature", "X-Alipay-Signature",
                     "Wechatpay-Signature", "Wechatpay-Timestamp", "Wechatpay-Nonce"})
            {
                if (const auto val = req.get_header(key); !val.empty())
                    headers.emplace(key, std::string{val});
            }

            const auto body = co_await req.read_full_body();
            const auto fact = rail->verify_and_parse_webhook(headers, body);
            if (!fact) { respond_error(req, fact.error()); co_return; }

            const auto settled = co_await engine->ingest_fact(*fact);
            if (!settled) { respond_error(req, settled.error()); co_return; }

            respond_document(req, cnetmod::json::object({
                {"accepted", true},
                {"deduplicated", settled->deduplicated},
                {"applied", settled->applied},
            }));
            co_return;
        },
        anonymous());
}

} // namespace cnetboot::billing
