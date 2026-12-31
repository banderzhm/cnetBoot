export module cnetboot.system.controller.role_controller;

import std;
import cnetboot.framework.web.openapi;
export import cnetboot.framework.web.request_service;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.system.service.role_service;

import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.system.dto.role_dto;

namespace cnetboot::system::detail {
auto role_page_spec() -> cnetboot::framework::web::api_route_spec;
}

export namespace cnetboot::system {

using role_service_resolver = cnetboot::framework::web::request_service<std::shared_ptr<role_service>>;

template<class Resolve = role_service_resolver>
void declare_role_routes(cnetmod::http::router& routes,
    Resolve resolve_service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {})
{
    namespace web = cnetboot::framework::web;
    web::api_router api{routes, std::move(openapi)};
    web::service_api<role_service>::scoped(api, std::move(resolve_service)).template page<admin_role_page>(
        detail::role_page_spec(),
        "keyword", to_role_page_response);
}

} // namespace cnetboot::system
