export module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.system.dto.inspection_dto;
import cnetboot.framework.web.openapi;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.system.service.system_inspection_service;
import cnetboot.system.service.session_inspection_service;

import cnetmod.coro.task;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;

namespace cnetboot::system::detail {
[[nodiscard]] auto handle_audit(system_inspection_service& service, cnetmod::http::request_context& request)
    -> cnetmod::task<cnetboot::framework::web::typed_api_result<audit_page_response>>;
}

export namespace cnetboot::system {

template <class Resolve>
void bind_inspection(cnetboot::framework::web::service_api<system_inspection_service, Resolve> inspection)
{
    inspection.template get<&system_inspection_service::permissions>(
        {.path = "/api/system/permissions",
            .summary = "List system permissions",
            .operation_id = "listSystemPermissions",
            .tag = "system",
            .permission = "system:permission:list"});
    inspection.template get<&system_inspection_service::permission_tree>(
        {.path = "/api/system/permissions/tree",
            .summary = "Get system permission tree",
            .operation_id = "getSystemPermissionTree",
            .tag = "system",
            .permission = "system:permission:list"});
    inspection.template get<&detail::handle_audit>(
        {.path = "/api/system/audit-logs",
            .summary = "List system audit logs",
            .operation_id = "listSystemAuditLogs",
            .tag = "system",
            .permission = "system:audit:list",
            .parameters = {
                {.name = "page", .schema_type = "integer", .description = {}},
                {.name = "page_size", .schema_type = "integer", .description = {}},
                {.name = "user_id", .schema_type = "integer", .description = {}},
                {.name = "action", .schema_type = "string", .description = {}},
                {.name = "resource", .schema_type = "string", .description = {}}
            }});
}

void bind_sessions(
    cnetboot::framework::web::service_api<session_inspection_service> sessions,
    cnetboot::framework::web::service_api<runtime_settings> config);

} // namespace cnetboot::system
