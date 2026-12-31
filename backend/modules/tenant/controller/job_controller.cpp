module cnetboot.tenant.controller.job_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.saas.async_job;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.dto.job_dto;

namespace cnetboot::tenant {

namespace web = cnetboot::framework::web;
namespace saas = cnetboot::framework::saas;

namespace {

auto job_status(saas::async_job_runner& service, const saas::tenant_scope& scope, std::string_view id)
    -> cnetmod::task<web::typed_api_result<dto::async_job_response>>
{
    const auto found = service.find(scope, id);
    if (!found)
        co_return std::unexpected{found.error()};
    co_return dto::async_job_response{
        .jobId = found->job_id,
        .kind = found->kind,
        .status = std::string{saas::to_string(found->status)},
        .progressPercent = found->progress_percent,
        .resultObjectKey = found->result_object_key,
        .errorMessage = found->error_message,
    };
}

} // namespace

void bind_job(cnetboot::framework::web::service_api<cnetboot::framework::saas::async_job_runner> api)
{
    api.get<&job_status>({
            .path = "/api/v1/saas/jobs/:id",
            .summary = "Query tenant async job status and progress",
            .operation_id = "getTenantAsyncJob",
            .tag = "saas",
            .permission = "saas:job:read",
        });
}

} // namespace cnetboot::tenant
