export module cnetboot.system.controller.authorization_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.web.openapi;
import cnetboot.system.service.authorization_service;

export namespace cnetboot::system {


void declare_authorization_routes(
    cnetmod::http::router& routes,
    std::shared_ptr<authorization_service> service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

} // namespace cnetboot::system
