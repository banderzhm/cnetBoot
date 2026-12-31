export module cnetboot.tenant.controller.oidc_auth_controller;

import std;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.oidc_auth_service;

export namespace cnetboot::tenant {

void bind_oidc(cnetboot::framework::web::service_api<oidc_auth_service> api);

} // namespace cnetboot::tenant
