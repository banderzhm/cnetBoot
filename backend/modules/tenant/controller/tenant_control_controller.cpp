module cnetboot.tenant.controller.tenant_control_controller;

import std;
import cnetboot.tenant.service.workspace_service;
import cnetmod.protocol.http;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.tenant.service.file_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.controller.file_controller;
import cnetboot.tenant.controller.api_key_controller;
import cnetboot.tenant.controller.webhook_controller;
import cnetboot.tenant.controller.workspace_controller;
import cnetboot.tenant.controller.job_controller;
import cnetboot.tenant.dto.tenant_control_dto;
import cnetboot.tenant.service.api_key_service;

namespace cnetboot::tenant {
namespace {

namespace web = cnetboot::framework::web;

} // namespace

void declare_tenant_control_routes(cnetmod::http::router& routes,
    tenant_control_context context)
{
    web::api_router api{routes, context.openapi, context.capsules};

    auto bind = [&]<class Service>(const std::shared_ptr<Service>& service, auto declare) {
        if (web::route_enabled(context.mode, context.capsules, service))
            declare(web::service_api<Service>::bind(api, context.mode, service));
    };
    bind(context.api_keys, bind_api_key);
    bind(context.webhooks, bind_webhook);
    bind(context.workspaces, bind_workspace);
    bind(context.jobs, bind_job);
    bind(context.lifecycle, [](web::service_api<tenant_lifecycle_service> lifecycle) {
        lifecycle.post<&tenant_lifecycle_service::suspend>({
                .path = "/api/v1/saas/tenants/suspend",
                .summary = "Suspend the active tenant across all lifecycle participants",
                .operation_id = "suspendTenant",
                .tag = "saas",
                .permission = "saas:tenant:suspend",
            });

        lifecycle.post<&tenant_lifecycle_service::export_archive>({
                .path = "/api/v1/saas/tenants/export",
                .summary = "Stream GDPR/compliance tenant data export into object storage",
                .operation_id = "exportTenantArchive",
                .tag = "saas",
                .permission = "saas:tenant:export",
            });
    });
    declare_file_routes(routes, {
        .capsules = context.capsules,
        .files = context.files,
        .openapi = context.openapi,
        .mode = context.mode,
    });
}

} // namespace cnetboot::tenant
