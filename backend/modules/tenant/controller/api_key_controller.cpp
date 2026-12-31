module cnetboot.tenant.controller.api_key_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.dto.api_key_dto;

namespace cnetboot::tenant {

void bind_api_key(cnetboot::framework::web::service_api<api_key_service> api)
{
    api.post<&api_key_service::create>({
                                           .path = "/api/v1/saas/api-keys",
                                           .summary = "Issue a tenant-scoped API key",
                                           .operation_id = "createTenantApiKey",
                                           .tag = "saas",
                                           .permission = "saas:apikey:create",
                                           .success_status = 201,
                                       })
        .del<&api_key_service::revoke_key>({
            .path = "/api/v1/saas/api-keys/:id",
            .summary = "Revoke a tenant-scoped API key",
            .operation_id = "revokeTenantApiKey",
            .tag = "saas",
            .permission = "saas:apikey:delete",
        });
}

} // namespace cnetboot::tenant
