module cnetboot.billing.controller.invoice_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.settlement_engine;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.dto.invoice_dto;
import cnetboot.billing.domain.money_ledger;

namespace cnetboot::billing {

namespace web = cnetboot::framework::web;
namespace saas = cnetboot::framework::saas;

namespace {

auto read_invoice(billing_engine& service, const saas::tenant_scope& scope, std::string_view id)
    -> cnetmod::task<web::typed_api_result<dto::invoice_response>>
{
    const auto inv = co_await service.get_invoice(scope, id);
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

} // namespace

void bind_invoice(cnetboot::framework::web::service_api<billing_engine>& api)
{
    api.get<&read_invoice>({
            .path = "/api/v1/billing/invoices/:id",
            .summary = "Query tenant invoice status and remaining refundable amount",
            .operation_id = "getBillingInvoice",
            .tag = "billing",
            .permission = "billing:invoice:read",
        });
}

} // namespace cnetboot::billing
