module cnetboot.tenant.controller.tenant_control_controller;

import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.dto.tenant_control_dto;

namespace cnetboot::tenant {
namespace web = cnetboot::framework::web;

void bind_lifecycle(web::service_api<tenant_lifecycle_service> lifecycle)
{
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
}

} // namespace cnetboot::tenant
