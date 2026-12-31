module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.chat.controller.chat_controller;

import std;
import cnetboot.chat.controller.chat_message_controller;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetmod.protocol.http;
import cnetboot.chat.controller.chat_route_context;
import cnetboot.chat.service.chat_service;
import cnetboot.framework.web.openapi;

export namespace cnetboot::chat {


void declare_chat_routes(
    cnetmod::http::router &routes,
    cnetboot::chat::chat_service_resolver resolve_chat,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

template<class Resolve>
void declare_chat_routes(cnetmod::http::router& routes, Resolve resolver,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {})
{
    namespace web = cnetboot::framework::web;
    web::api_router api{routes, std::move(openapi)};
    web::service_api<chat_service>::scoped(api, resolver).template crud<detail::session_resource>();
    detail::bind_messages(api, std::move(resolver));
}

} // namespace cnetboot::chat
