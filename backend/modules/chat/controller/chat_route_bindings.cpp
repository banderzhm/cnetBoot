module cnetboot.chat.controller.chat_message_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.rate_limit;

namespace cnetboot::chat::detail {
namespace web = cnetboot::framework::web;

auto message_list_spec() -> web::api_route_spec
{
    return {
        .path = "/api/v1/chat/sessions/:id/messages",
        .summary = "List messages in a chat session",
        .operation_id = "listChatMessages",
        .tag = "chat",
        .permission = "chat:session:list",
        .parameters = {
            {.name = "page", .schema_type = "integer"},
            {.name = "page_size", .schema_type = "integer"}
        }
    };
}

auto message_send_spec() -> web::api_route_spec
{
    return {
        .path = "/api/v1/chat/sessions/:id/messages",
        .summary = "Send a chat message (JSON or SSE stream)",
        .operation_id = "sendChatMessage",
        .tag = "chat",
        .permission = "chat:message:send",
        .metadata = web::with_rate_limit(
            cnetboot::security::requires_permission("chat:message:send"),
            web::rate_limit_policy::ai),
        .event_stream = true,
        .required_body_fields = {"content"}
    };
}

} // namespace cnetboot::chat::detail
