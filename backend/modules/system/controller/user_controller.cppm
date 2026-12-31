export module cnetboot.system.controller.user_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.openapi;
export import cnetboot.framework.web.request_service;
import cnetboot.system.service.user_service;

import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.system.dto.user_dto;

namespace cnetboot::system::detail {
auto user_page_spec() -> cnetboot::framework::web::api_route_spec;
}

export namespace cnetboot::system {

using user_service_resolver = cnetboot::framework::web::request_service<std::unique_ptr<user_service>>;


template<class Resolve = user_service_resolver>
void declare_user_routes(cnetmod::http::router& routes,
    Resolve resolve_service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {})
{
    namespace web = cnetboot::framework::web;
    web::api_router api{routes, std::move(openapi)};
    web::service_api<user_service>::scoped(api, std::move(resolve_service)).template page<user_page_response>(
        detail::user_page_spec(),
        "userName", to_user_page_response);
}

} // namespace cnetboot::system
