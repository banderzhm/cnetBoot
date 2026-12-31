export module cnetboot.billing.controller.refund_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.settlement_engine;

export namespace cnetboot::billing {

void bind_refund(cnetboot::framework::web::service_api<billing_engine>& api);

} // namespace cnetboot::billing
