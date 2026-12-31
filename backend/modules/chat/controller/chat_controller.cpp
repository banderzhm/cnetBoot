module;

#include <cnetmod/json_codec.hpp>

module cnetboot.chat.controller.chat_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.chat.controller.chat_route_context;

namespace cnetboot::chat {

void declare_chat_routes(
    cnetmod::http::router &routes,
    cnetboot::chat::chat_service_resolver resolve_chat,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi) {
  declare_chat_routes<chat_service_resolver>(routes, std::move(resolve_chat), std::move(openapi));
}

} // namespace cnetboot::chat
