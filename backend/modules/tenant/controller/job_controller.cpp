module cnetboot.tenant.controller.job_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.job_service;
import cnetboot.tenant.dto.job_dto;

namespace cnetboot::tenant {

void bind_job(cnetboot::framework::web::service_api<job_service> api)
{
    api.get<&job_service::status>({
            .path = "/api/v1/saas/jobs/:id",
            .summary = "Query tenant async job status and progress",
            .operation_id = "getTenantAsyncJob",
            .tag = "saas",
            .permission = "saas:job:read",
        });
}

} // namespace cnetboot::tenant
