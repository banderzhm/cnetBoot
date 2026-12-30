module;

#include <cnetmod/json_codec.hpp>

module cnetboot.chat.controller.chat_route_context;

import std;
import cnetmod.protocol.http;
import cnetboot.chat.dto.chat;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.rate_limit;

namespace cnetboot::chat::detail {

namespace web = cnetboot::framework::web;

void declare_chat_handlers(cnetmod::http::router &routes,
                           const chat_route_context &services) {
  auto ctx = std::make_shared<chat_route_context>(services);
  web::api_router api{routes, ctx->openapi};

  api.post_json<cnetboot::chat::dto::chat_session_request>(
      {.path = "/api/v1/chat/sessions",
       .summary = "Create a new chat session",
       .operation_id = "createChatSession",
       .tag = "chat",
       .permission = "chat:session:create"},
      [ctx](cnetmod::http::request_context &req,
            const cnetboot::chat::dto::chat_session_request &body) {
        return handle_session_create(req, body, *ctx);
      });

  api.get_json(
      {.path = "/api/v1/chat/sessions",
       .summary = "List chat sessions with pagination",
       .operation_id = "listChatSessions",
       .tag = "chat",
       .permission = "chat:session:list",
       .parameters = {{.name = "page", .schema_type = "integer"},
                      {.name = "page_size", .schema_type = "integer"},
                      {.name = "category"}}},
      [ctx](cnetmod::http::request_context &req) {
        return handle_session_list(req, *ctx);
      });

  api.get_json(
      {.path = "/api/v1/chat/sessions/:id",
       .summary = "Get a chat session by ID",
       .operation_id = "getChatSession",
       .tag = "chat",
       .permission = "chat:session:list"},
      [ctx](cnetmod::http::request_context &req) {
        return handle_session_read(req, *ctx);
      });

  api.patch_json<cnetboot::chat::dto::chat_session_request>(
      {.path = "/api/v1/chat/sessions/:id",
       .summary = "Update a chat session",
       .operation_id = "updateChatSession",
       .tag = "chat",
       .permission = "chat:session:update"},
      [ctx](cnetmod::http::request_context &req,
            const cnetboot::chat::dto::chat_session_request &body) {
        return handle_session_update(req, body, *ctx);
      });

  api.del_json(
      {.path = "/api/v1/chat/sessions/:id",
       .summary = "Delete a chat session",
       .operation_id = "deleteChatSession",
       .tag = "chat",
       .permission = "chat:session:delete"},
      [ctx](cnetmod::http::request_context &req) {
        return handle_session_delete(req, *ctx);
      });

  api.get_json(
      {.path = "/api/v1/chat/sessions/:id/messages",
       .summary = "List messages in a chat session",
       .operation_id = "listChatMessages",
       .tag = "chat",
       .permission = "chat:session:list",
       .parameters = {{.name = "page", .schema_type = "integer"},
                      {.name = "page_size", .schema_type = "integer"}}},
      [ctx](cnetmod::http::request_context &req) {
        return handle_message_list(req, *ctx);
      });

  api.raw_post<cnetboot::chat::dto::chat_message_request>(
      {.path = "/api/v1/chat/sessions/:id/messages",
       .summary = "Send a chat message (JSON or SSE stream)",
       .operation_id = "sendChatMessage",
       .tag = "chat",
       .permission = "chat:message:send",
       .metadata = web::with_rate_limit(
           cnetboot::security::requires_permission("chat:message:send"),
           web::rate_limit_policy::ai),
       .event_stream = true,
       .required_body_fields = {"content"}},
      [ctx](cnetmod::http::request_context &req) {
        return handle_message_send(req, *ctx);
      });
}

} // namespace cnetboot::chat::detail
