export module cnetboot.tenant.controller.webhook_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.service.webhook_resource_service;

export namespace cnetboot::tenant {

void bind_webhook(cnetboot::framework::web::service_api<webhook_resource_service> api);

} // namespace cnetboot::tenant
