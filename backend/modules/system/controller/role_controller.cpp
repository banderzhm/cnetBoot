module cnetboot.system.controller.role_controller;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.system.domain.sys_role;
import cnetboot.system.dto.inspection;
import cnetboot.system.service.role_service;

namespace cnetboot::system {
namespace {

struct role_route_dependencies
{
    role_service_resolver resolve_service;
};

[[nodiscard]] auto handle_list_roles(cnetmod::http::request_context& request,
    const role_route_dependencies& dependencies) -> cnetmod::task<void>
{
    auto service = dependencies.resolve_service(request);
    if (!service)
    {
        cnetboot::framework::web::respond_error(request, service.error());
        co_return;
    }
    const auto query = request.query_string();
    const auto page = cnetboot::framework::pagination::page_request{
        .page = cnetboot::framework::web::query::integer(query, "page").value_or(1),
        .page_size = cnetboot::framework::web::query::integer(query, "page_size")
                         .value_or(cnetboot::framework::pagination::default_page_size),
    };
    const auto result = co_await (*service)->page(
        page, cnetmod::http::url_decode(cnetmod::http::parse_query_param(query, "keyword")));
    if (!result)
    {
        cnetboot::framework::web::respond_error(request, result.error());
        co_return;
    }
    admin_role_page out;
    out.items.reserve(result->items.size());
    for (const auto& role : result->items)
    {
        out.items.push_back(admin_role_item{
            .id = role.role_id,
            .name = role.role_name,
            .code = role.role_key,
            .sort = role.role_sort,
            .status = role.status == 0 ? "active" : "disabled",
        });
    }
    out.total = result->total;
    out.page = result->page;
    out.page_size = result->page_size;
    cnetboot::framework::web::respond_json(request, out);
    co_return;
}

} // namespace

void declare_role_routes(cnetmod::http::router& routes,
    role_service_resolver resolve_service)
{
    if (!resolve_service)
        throw std::invalid_argument{"role routes require a service resolver"};
    routes.get("/api/system/roles",
        cnetboot::framework::web::route_handler<role_route_dependencies>{
            role_route_dependencies{std::move(resolve_service)}, &handle_list_roles},
        cnetboot::security::requires_permission("system:role:list"));
}

} // namespace cnetboot::system
