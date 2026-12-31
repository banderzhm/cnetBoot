module cnetboot.billing.controller.checkout_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.billing_service;
import cnetboot.billing.dto.checkout_dto;

namespace cnetboot::billing {

void bind_checkout(cnetboot::framework::web::service_api<billing_service>& api)
{
    api.post<&billing_service::checkout>({
            .path = "/api/v1/billing/checkout",
            .summary = "Create subscription invoice checkout on alipay, wechat_pay, or stripe",
            .operation_id = "createBillingCheckout",
            .tag = "billing",
            .permission = "billing:checkout:create",
            .success_status = 201,
        });
}

} // namespace cnetboot::billing
