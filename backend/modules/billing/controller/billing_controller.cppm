export module cnetboot.billing.controller.billing_controller;

import std;
import cnetboot.framework.web.resource_engine;
import cnetboot.billing.service.billing_service;

export namespace cnetboot::billing {

void bind_billing(cnetboot::framework::web::service_api<billing_service> api);

} // namespace cnetboot::billing
