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

template <class Resolve>
void bind_chat(cnetboot::framework::web::service_api<chat_service, Resolve> service)
{
    service.template crud<detail::session_resource>();
    detail::bind_messages(service);
}

} // namespace cnetboot::chat
