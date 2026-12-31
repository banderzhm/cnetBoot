module cnetboot.tenant.controller.workspace_controller;

import std;
import cnetboot.tenant.service.workspace_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.saas.access_scope;
import cnetboot.tenant.dto.workspace_dto;

namespace cnetboot::tenant {

void bind_workspace(cnetboot::framework::web::service_api<workspace_service> api)
{
    constexpr auto invite = cnetboot::framework::web::tenant_action(&workspace_service::invite);
    api.post<invite>({
            .path = "/api/v1/saas/workspaces/invites",
            .summary = "Create a workspace invitation token",
            .operation_id = "createWorkspaceInvite",
            .tag = "saas",
            .permission = "saas:workspace:invite",
            .success_status = 201,
        });
}

} // namespace cnetboot::tenant
