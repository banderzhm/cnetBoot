export module cnetboot.tenant.controller.workspace_controller;

import std;
import cnetboot.tenant.service.workspace_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.saas.access_scope;

export namespace cnetboot::tenant {

void bind_workspace(cnetboot::framework::web::service_api<workspace_service> api);

} // namespace cnetboot::tenant
