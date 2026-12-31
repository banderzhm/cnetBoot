export module cnetboot.tenant.controller.job_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.saas.async_job;

export namespace cnetboot::tenant {

void bind_job(cnetboot::framework::web::service_api<cnetboot::framework::saas::async_job_runner> api);

} // namespace cnetboot::tenant
