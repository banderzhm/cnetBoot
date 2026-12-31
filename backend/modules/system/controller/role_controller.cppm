export module cnetboot.system.controller.role_controller;

import std;
import cnetboot.framework.web.openapi;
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

template<class Resolve>
void bind_roles(cnetboot::framework::web::service_api<role_service, Resolve> service)
{
    service.template page<admin_role_page>(
        detail::role_page_spec(),
        "keyword", to_role_page_response);
}

} // namespace cnetboot::system
