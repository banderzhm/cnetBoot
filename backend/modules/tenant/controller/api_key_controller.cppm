export module cnetboot.tenant.controller.api_key_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.api_key_service;

export namespace cnetboot::tenant {

void bind_api_key(cnetboot::framework::web::service_api<api_key_service> api);

} // namespace cnetboot::tenant
