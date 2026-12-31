module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.audit.record;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.dto.inspection_dto;
import cnetboot.system.service.system_inspection_service;
import cnetboot.system.service.session_inspection_service;

namespace cnetboot::system {
namespace detail {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

[[nodiscard]] auto handle_permissions(system_inspection_service& service)
    -> cnetmod::task<web::typed_api_result<std::vector<admin_permission>>>
{
    auto result = co_await service.permissions();
    if (!result) { co_return std::unexpected{result.error()}; }
    co_return to_permissions(*result);
}

[[nodiscard]] auto handle_permission_tree(system_inspection_service& service)
    -> cnetmod::task<web::typed_api_result<std::vector<admin_permission_tree>>>
{
    auto result = co_await service.permissions();
    if (!result) { co_return std::unexpected{result.error()}; }
    co_return to_permission_tree(*result);
}

[[nodiscard]] auto handle_audit(system_inspection_service& service, cnetmod::http::request_context& request)
    -> cnetmod::task<web::typed_api_result<audit_page_response>>
{
    const auto q = web::route_query(request);
    const auto filters = web::query::bind<audit_filter>(q, web::query::unknown_fields::ignore,
        web::query::optional("user_id", &audit_filter::user_id),
        web::query::defaulted("action", &audit_filter::action, ""),
        web::query::defaulted("resource", &audit_filter::resource, ""));
    if (!filters) co_return std::unexpected{error_code::request_invalid_argument};
    auto result = co_await service.audit_page(web::query::page(q),
        filters->user_id, filters->action, filters->resource);
    if (!result) { co_return std::unexpected{result.error()}; }
    co_return to_audit_page(*result);
}

auto settings(const std::vector<runtime_setting_item>& items)
    -> cnetmod::task<web::typed_api_result<std::vector<runtime_setting_item>>>
{
    co_return items;
}

} // namespace

void declare_session_routes(cnetmod::http::router& routes,
    inspection_route_context deps,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    namespace web = cnetboot::framework::web;
    web::api_router api{routes, std::move(openapi)};
    web::service_api sessions{api, std::make_shared<session_inspection_service>(std::move(deps.sessions))};
    web::service_api config{api, std::make_shared<std::vector<runtime_setting_item>>(std::move(deps.settings))};
    sessions.get<&session_inspection_service::list>(
        {.path = "/api/system/sessions", .summary = "List system sessions",
         .operation_id = "listSystemSessions", .tag = "system",
         .permission = "system:session:list"});
    sessions.del<&session_inspection_service::revoke>(
        {.path = "/api/system/sessions/:user_id", .summary = "Revoke system sessions",
         .operation_id = "revokeSystemSessions", .tag = "system",
         .permission = "system:session:revoke"});
    sessions.get<&session_inspection_service::history>(
        {.path = "/api/system/sessions/:user_id/history", .summary = "Get system session history",
         .operation_id = "getSystemSessionHistory", .tag = "system",
         .permission = "system:session:list"});
    config.get<&detail::settings>(
        {.path = "/api/system/settings", .summary = "List system settings",
         .operation_id = "listSystemSettings", .tag = "system",
         .permission = "system:setting:list"});
}

} // namespace cnetboot::system
