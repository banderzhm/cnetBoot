export module cnetboot.system.controller.user_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.openapi;
import cnetboot.system.service.user_service;

import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.system.dto.user_dto;

namespace cnetboot::system::detail {
auto user_page_spec() -> cnetboot::framework::web::api_route_spec;
}

export namespace cnetboot::system {

template<class Resolve>
void bind_users(cnetboot::framework::web::service_api<user_service, Resolve> service)
{
    service.template page<user_page_response>(
        detail::user_page_spec(),
        "userName", to_user_page_response);
}

} // namespace cnetboot::system
