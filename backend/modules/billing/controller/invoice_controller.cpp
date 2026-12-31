module cnetboot.billing.controller.invoice_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.billing_service;
import cnetboot.billing.dto.invoice_dto;

namespace cnetboot::billing {

void bind_invoice(cnetboot::framework::web::service_api<billing_service>& api)
{
    api.get<&billing_service::read_invoice>({
            .path = "/api/v1/billing/invoices/:id",
            .summary = "Query tenant invoice status and remaining refundable amount",
            .operation_id = "getBillingInvoice",
            .tag = "billing",
            .permission = "billing:invoice:read",
        });
}

} // namespace cnetboot::billing
