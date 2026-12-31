export module cnetboot.system.controller.auth_controller;

import std;
import cnetboot.system.service.permission_service;
import cnetmod.protocol.http;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.rate_limit;
import cnetboot.system.service.auth_service;

export namespace cnetboot::system {

struct auth_route_dependencies
{
    std::shared_ptr<auth_service> service;
    std::shared_ptr<permission_service> permissions;
    std::shared_ptr<const cnetboot::framework::web::edge_options> edge;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi{};
};

void declare_auth_routes(cnetmod::http::router& routes,
    auth_route_dependencies dependencies,
    cnetboot::framework::web::route_mode mode = cnetboot::framework::web::route_mode::live);

} // namespace cnetboot::system
