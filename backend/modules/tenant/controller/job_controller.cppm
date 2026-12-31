export module cnetboot.tenant.controller.job_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.job_service;

export namespace cnetboot::tenant {

void bind_job(cnetboot::framework::web::service_api<job_service> api);

} // namespace cnetboot::tenant
