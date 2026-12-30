export module cnetboot.system.controller.role_controller;

import std;
import cnetboot.framework.web.openapi;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.system.service.role_service;

export namespace cnetboot::system {

using role_service_resolver = std::function<std::expected<
    std::shared_ptr<role_service>, cnetboot::framework::error::error_code>(
    const cnetmod::http::request_context&)>;

void declare_role_routes(cnetmod::http::router& routes,
    role_service_resolver resolve_service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

} // namespace cnetboot::system
