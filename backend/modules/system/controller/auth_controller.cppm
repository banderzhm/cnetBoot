export module cnetboot.system.controller.auth_controller;

import std;
import cnetboot.framework.web.resource_engine;
import cnetboot.system.service.permission_service;
import cnetmod.protocol.http;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.rate_limit;
import cnetboot.system.service.auth_service;

export namespace cnetboot::system {

void bind_auth(
    cnetboot::framework::web::service_api<auth_service> auth,
    std::shared_ptr<const cnetboot::framework::web::edge_options> edge);

void bind_permissions(cnetboot::framework::web::service_api<permission_service> permissions);

} // namespace cnetboot::system
