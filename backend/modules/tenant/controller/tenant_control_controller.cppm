export module cnetboot.tenant.controller.tenant_control_controller;

import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.tenant_lifecycle_service;

export namespace cnetboot::tenant {

void bind_lifecycle(cnetboot::framework::web::service_api<tenant_lifecycle_service> api);

} // namespace cnetboot::tenant
