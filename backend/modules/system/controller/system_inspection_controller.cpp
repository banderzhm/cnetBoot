module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.api_router;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.audit.record;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.security.authorization;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.system.domain.sys_login_history;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.dto.inspection;
import cnetboot.system.service.login_history_service;
import cnetboot.system.service.system_inspection_service;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

struct inspection_dependencies
{
    system_inspection_service_resolver resolve_service;
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions;
    std::shared_ptr<login_history_service> login_history;
    std::vector<system_runtime_setting> settings;
};

[[nodiscard]] auto menu_kind(std::string_view raw) -> std::string
{
    if (raw == "M") return "directory";
    if (raw == "C") return "menu";
    return "button";
}

[[nodiscard]] auto to_permission(const sys_menu& value) -> admin_permission
{
    return {
        .id = value.menu_id,
        .parent_id = value.parent_id,
        .name = value.menu_name,
        .type = menu_kind(value.menu_type),
        .code = value.permission,
        .route_path = value.path,
        .component = value.component,
        .icon = value.icon,
        .sort = value.order_num,
        .visible = value.visible == 0 ? 1 : 0,
        .status = value.status == 0 ? "active" : "disabled",
    };
}

[[nodiscard]] auto to_permission_tree(const sys_menu& value, const std::vector<sys_menu>& all)
    -> admin_permission_tree
{
    admin_permission_tree node{
        .id = value.menu_id,
        .parent_id = value.parent_id,
        .name = value.menu_name,
        .type = menu_kind(value.menu_type),
        .code = value.permission,
        .route_path = value.path,
        .component = value.component,
        .icon = value.icon,
        .sort = value.order_num,
        .visible = value.visible == 0 ? 1 : 0,
        .status = value.status == 0 ? "active" : "disabled",
    };
    for (const auto& candidate : all)
    {
        if (candidate.parent_id == value.menu_id)
            node.children.push_back(to_permission_tree(candidate, all));
    }
    return node;
}

[[nodiscard]] auto handle_permissions(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<std::vector<admin_permission>>>
{
    auto service = deps.resolve_service(request);
    if (!service) { co_return std::unexpected{service.error()}; }
    auto result = co_await (*service)->permissions();
    if (!result) { co_return std::unexpected{result.error()}; }
    std::vector<admin_permission> items;
    items.reserve(result->size());
    for (const auto& m : *result) items.push_back(to_permission(m));
    co_return items;
}

[[nodiscard]] auto handle_permission_tree(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<std::vector<admin_permission_tree>>>
{
    auto service = deps.resolve_service(request);
    if (!service) { co_return std::unexpected{service.error()}; }
    auto result = co_await (*service)->permissions();
    if (!result) { co_return std::unexpected{result.error()}; }
    std::vector<admin_permission_tree> items;
    for (const auto& m : *result)
        if (m.parent_id == 0) items.push_back(to_permission_tree(m, *result));
    co_return items;
}

[[nodiscard]] auto handle_audit(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<audit_page_response>>
{
    auto service = deps.resolve_service(request);
    if (!service) { co_return std::unexpected{service.error()}; }
    const auto q = web::route_query(request);
    auto result = co_await (*service)->audit_page(
        {.page = web::query::integer(q, "page").value_or(1),
         .page_size = web::query::integer(q, "page_size")
                          .value_or(cnetboot::framework::pagination::default_page_size)},
        web::query::integer(q, "user_id"),
        cnetmod::http::url_decode(cnetmod::http::parse_query_param(q, "action")),
        cnetmod::http::url_decode(cnetmod::http::parse_query_param(q, "resource")));
    if (!result) { co_return std::unexpected{result.error()}; }
    audit_page_response out{
        .total = result->total, .page = result->page, .page_size = result->page_size};
    out.items.reserve(result->items.size());
    for (const auto& row : result->items)
    {
        out.items.push_back(audit_record_item{
            .id = static_cast<std::int64_t>(row.id),
            .actor_user_id = static_cast<std::int64_t>(row.actor_user_id),
            .actor_username = row.actor_username,
            .action_name = row.action_name,
            .resource_name = row.resource_name,
            .status_code = row.status_code,
            .client_ip = row.source_ip,
            .user_agent = row.user_agent,
            .request_id = row.request_id,
            .method = row.request_method,
            .path = row.request_path,
            .detail = row.detail,
            .created_at = audit_created_at(row),
        });
    }
    co_return out;
}

[[nodiscard]] auto handle_sessions(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<std::vector<online_session_item>>>
{
    if (!deps.sessions) { co_return std::unexpected{error_code::upstream_unavailable}; }
    auto sessions = co_await deps.sessions->list();
    if (!sessions) { co_return std::unexpected{sessions.error()}; }
    std::vector<online_session_item> items;
    items.reserve(sessions->size());
    for (const auto& s : *sessions)
    {
        items.push_back(online_session_item{
            .session_id = s.session_id,
            .user_id = s.user_id,
            .username = s.username,
            .ip = s.ip,
            .user_agent = s.user_agent,
            .location = s.location,
            .isp = s.isp,
            .login_at = s.login_at,
            .last_seen = s.last_seen,
        });
    }
    co_return items;
}

[[nodiscard]] auto handle_session_history(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<std::vector<login_history_item>>>
{
    const auto user_id = web::query::path_id(web::route_parameter(request, "user_id"));
    if (!user_id || !deps.login_history)
    {
        co_return std::unexpected{user_id ? error_code::upstream_unavailable : error_code::request_invalid_argument};
    }
    auto history = co_await deps.login_history->recent(static_cast<std::int64_t>(*user_id));
    if (!history) { co_return std::unexpected{history.error()}; }
    std::vector<login_history_item> items;
    items.reserve(history->size());
    for (const auto& row : *history)
    {
        items.push_back(login_history_item{
            .id = row.id,
            .user_id = row.user_id,
            .username = row.username,
            .ip = row.ip,
            .location_text = row.location_text,
            .isp = row.isp,
            .user_agent = row.user_agent,
            .lookup_status = row.lookup_status,
            .login_at = login_history_time(row),
        });
    }
    co_return items;
}

[[nodiscard]] auto handle_session_kick(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<revocation_count>>
{
    const auto user_id = web::query::path_id(web::route_parameter(request, "user_id"));
    if (!user_id || !deps.sessions)
    {
        co_return std::unexpected{user_id ? error_code::upstream_unavailable : error_code::request_invalid_argument};
    }
    auto revoked = co_await deps.sessions->revoke_user(static_cast<std::int64_t>(*user_id));
    if (!revoked) { co_return std::unexpected{revoked.error()}; }
    co_return revocation_count{.revoked = static_cast<std::int64_t>(*revoked)};
}

[[nodiscard]] auto handle_settings(cnetmod::http::request_context& request,
    const inspection_dependencies& deps) -> cnetmod::task<web::typed_api_result<std::vector<runtime_setting_item>>>
{
    std::vector<runtime_setting_item> items;
    items.reserve(deps.settings.size());
    for (const auto& s : deps.settings)
        items.push_back(runtime_setting_item{.key = s.key, .value = s.value});
    co_return items;
}

} // namespace

void declare_system_inspection_routes(cnetmod::http::router& routes,
    system_inspection_service_resolver resolve_service,
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions,
    std::shared_ptr<login_history_service> login_history,
    std::vector<system_runtime_setting> settings,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    if (!resolve_service)
        throw std::invalid_argument{"system inspection routes require a service resolver"};
    inspection_dependencies deps{
        .resolve_service = std::move(resolve_service),
        .sessions = std::move(sessions),
        .login_history = std::move(login_history),
        .settings = std::move(settings),
    };
    auto handler = [shared = std::make_shared<inspection_dependencies>(std::move(deps))](auto fn) {
        return [shared, fn](cnetmod::http::request_context& req) { return fn(req, *shared); };
    };
    cnetboot::framework::web::api_router api{routes, std::move(openapi)};
    api.get_json(
        {.path = "/api/system/permissions", .summary = "List system permissions",
         .operation_id = "listSystemPermissions", .tag = "system",
         .permission = "system:permission:list"},
        handler(&handle_permissions));
    api.get_json(
        {.path = "/api/system/permissions/tree", .summary = "Get system permission tree",
         .operation_id = "getSystemPermissionTree", .tag = "system",
         .permission = "system:permission:list"},
        handler(&handle_permission_tree));
    api.get_json(
        {.path = "/api/system/audit-logs", .summary = "List system audit logs",
         .operation_id = "listSystemAuditLogs", .tag = "system",
         .permission = "system:audit:list",
         .parameters = {{.name = "page", .schema_type = "integer", .description = {}},
                        {.name = "page_size", .schema_type = "integer", .description = {}},
                        {.name = "user_id", .schema_type = "integer", .description = {}},
                        {.name = "action", .schema_type = "string", .description = {}},
                        {.name = "resource", .schema_type = "string", .description = {}}}},
        handler(&handle_audit));
    api.get_json(
        {.path = "/api/system/sessions", .summary = "List system sessions",
         .operation_id = "listSystemSessions", .tag = "system",
         .permission = "system:session:list"},
        handler(&handle_sessions));
    api.del_json(
        {.path = "/api/system/sessions/:user_id", .summary = "Revoke system sessions",
         .operation_id = "revokeSystemSessions", .tag = "system",
         .permission = "system:session:revoke"},
        handler(&handle_session_kick));
    api.get_json(
        {.path = "/api/system/sessions/:user_id/history", .summary = "Get system session history",
         .operation_id = "getSystemSessionHistory", .tag = "system",
         .permission = "system:session:list"},
        handler(&handle_session_history));
    api.get_json(
        {.path = "/api/system/settings", .summary = "List system settings",
         .operation_id = "listSystemSettings", .tag = "system",
         .permission = "system:setting:list"},
        handler(&handle_settings));
}

} // namespace cnetboot::system
