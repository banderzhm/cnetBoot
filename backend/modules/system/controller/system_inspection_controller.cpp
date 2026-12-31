module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.system.dto.inspection_dto;
import cnetboot.system.service.system_inspection_service;
import cnetboot.system.service.session_inspection_service;

namespace cnetboot::system {
namespace detail {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

[[nodiscard]] auto handle_audit(system_inspection_service& service, cnetmod::http::request_context& request)
    -> cnetmod::task<web::typed_api_result<audit_page_response>>
{
    const auto q = web::route_query(request);
    auto filters = web::query::bind<audit_filter>(
        q,
        web::query::unknown_fields::ignore,
        web::query::optional("user_id", &audit_filter::user_id),
        web::query::defaulted("action", &audit_filter::action, ""),
        web::query::defaulted("resource", &audit_filter::resource, ""));
    if (!filters)
        co_return std::unexpected{error_code::request_invalid_argument};
    co_return co_await service.audit_page(web::query::page(q), std::move(*filters));
}

auto settings(const runtime_settings& snapshot)
    -> cnetmod::task<web::typed_api_result<std::vector<runtime_setting_item>>>
{
    co_return snapshot.items;
}

} // namespace

void bind_sessions(
    cnetboot::framework::web::service_api<session_inspection_service> sessions,
    cnetboot::framework::web::service_api<runtime_settings> config)
{
    namespace web = cnetboot::framework::web;
    sessions.get<&session_inspection_service::list>(
        {.path = "/api/system/sessions",
            .summary = "List system sessions",
            .operation_id = "listSystemSessions",
            .tag = "system",
            .permission = "system:session:list"});
    sessions.del<&session_inspection_service::revoke>(
        {.path = "/api/system/sessions/:user_id",
            .summary = "Revoke system sessions",
            .operation_id = "revokeSystemSessions",
            .tag = "system",
            .permission = "system:session:revoke"});
    sessions.get<&session_inspection_service::history>(
        {.path = "/api/system/sessions/:user_id/history",
            .summary = "Get system session history",
            .operation_id = "getSystemSessionHistory",
            .tag = "system",
            .permission = "system:session:list"});
    config.get<&detail::settings>(
        {.path = "/api/system/settings",
            .summary = "List system settings",
            .operation_id = "listSystemSettings",
            .tag = "system",
            .permission = "system:setting:list"});
}

} // namespace cnetboot::system
