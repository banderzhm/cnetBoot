module cnetboot.billing.controller.refund_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.billing_service;
import cnetboot.billing.dto.refund_dto;

namespace cnetboot::billing {

void bind_refund(cnetboot::framework::web::service_api<billing_service>& api)
{
    api.post<&billing_service::refund>({
            .path = "/api/v1/billing/refunds",
            .summary = "Request guarded partial or full refund on a paid invoice",
            .operation_id = "createBillingRefund",
            .tag = "billing",
            .permission = "billing:refund:create",
            .success_status = 201,
        });
}

} // namespace cnetboot::billing
