export module cnetboot.tenant.controller.oidc_auth_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.service.oidc_auth_service;

export namespace cnetboot::tenant {

struct oidc_auth_context
{
    std::shared_ptr<oidc_auth_service> service;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    cnetboot::framework::web::route_mode mode{cnetboot::framework::web::route_mode::live};
};

void declare_oidc_auth_routes(cnetmod::http::router& routes, oidc_auth_context context);

} // namespace cnetboot::tenant
