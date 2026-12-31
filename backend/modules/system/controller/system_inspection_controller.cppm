export module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.system.dto.inspection_dto;
import cnetboot.framework.web.openapi;
export import cnetboot.framework.web.request_service;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.system.service.system_inspection_service;
import cnetboot.system.service.session_inspection_service;

import cnetmod.coro.task;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;

namespace cnetboot::system::detail {
[[nodiscard]] auto handle_permissions(system_inspection_service& service)
    -> cnetmod::task<cnetboot::framework::web::typed_api_result<std::vector<admin_permission>>>;
[[nodiscard]] auto handle_permission_tree(system_inspection_service& service)
    -> cnetmod::task<cnetboot::framework::web::typed_api_result<std::vector<admin_permission_tree>>>;
[[nodiscard]] auto handle_audit(system_inspection_service& service, cnetmod::http::request_context& request)
    -> cnetmod::task<cnetboot::framework::web::typed_api_result<audit_page_response>>;
}

export namespace cnetboot::system {

using system_inspection_service_resolver =
    cnetboot::framework::web::request_service<std::shared_ptr<system_inspection_service>>;

struct inspection_route_context
{
    system_inspection_service_resolver resolve_service;
    session_inspection_service sessions{nullptr, nullptr};
    std::vector<runtime_setting_item> settings;
};

template<class Resolve>
void declare_inspection_queries(cnetmod::http::router& routes, Resolve resolve,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    namespace web = cnetboot::framework::web;
    auto inspection = web::service_api<system_inspection_service>::scoped(
        web::api_router{routes, std::move(openapi)}, std::move(resolve));
    inspection.template get<&detail::handle_permissions>(
        {.path = "/api/system/permissions", .summary = "List system permissions",
         .operation_id = "listSystemPermissions", .tag = "system",
         .permission = "system:permission:list"});
    inspection.template get<&detail::handle_permission_tree>(
        {.path = "/api/system/permissions/tree", .summary = "Get system permission tree",
         .operation_id = "getSystemPermissionTree", .tag = "system",
         .permission = "system:permission:list"});
    inspection.template get<&detail::handle_audit>(
        {.path = "/api/system/audit-logs", .summary = "List system audit logs",
         .operation_id = "listSystemAuditLogs", .tag = "system",
         .permission = "system:audit:list",
         .parameters = {{.name = "page", .schema_type = "integer", .description = {}},
                        {.name = "page_size", .schema_type = "integer", .description = {}},
                        {.name = "user_id", .schema_type = "integer", .description = {}},
                        {.name = "action", .schema_type = "string", .description = {}},
                        {.name = "resource", .schema_type = "string", .description = {}}}});
}

void declare_session_routes(cnetmod::http::router& routes,
    inspection_route_context deps,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

// Hosts with runtime-supplied dependencies can still register both groups together.
inline void declare_system_inspection_routes(cnetmod::http::router& routes,
    inspection_route_context deps,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {})
{
    declare_inspection_queries(routes, std::move(deps.resolve_service), openapi);
    declare_session_routes(routes, std::move(deps), std::move(openapi));
}

} // namespace cnetboot::system
