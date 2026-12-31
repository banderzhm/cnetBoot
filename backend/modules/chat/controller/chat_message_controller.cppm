export module cnetboot.chat.controller.chat_message_controller;

import std;
import cnetmod.protocol.http;
import cnetmod.coro.task;
import cnetboot.chat.service.chat_service;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.dto.chat_message_dto;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.error_response;

namespace cnetboot::chat::detail {
namespace web = cnetboot::framework::web;
auto message_list_spec() -> web::api_route_spec;
auto message_send_spec() -> web::api_route_spec;
auto handle_message_list(chat_service& service, cnetmod::http::request_context &context)
    -> cnetmod::task<web::typed_api_result<cnetboot::chat::dto::chat_page_response<
        cnetboot::chat::dto::chat_message_response>>>;
auto handle_message_send(cnetmod::http::request_context&, chat_service&) -> cnetmod::task<void>;
}

export namespace cnetboot::chat::detail {

template<class Resolve>
void bind_messages(cnetboot::framework::web::api_router& api, Resolve resolve)
{
    web::service_api<chat_service>::scoped(api, resolve)
        .template get<&handle_message_list>(message_list_spec());
    api.raw_post<dto::chat_message_request>(message_send_spec(),
        [resolve = std::move(resolve)](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            auto service = resolve(req);
            if (!service)
            {
                web::respond_error(req, service.error());
                co_return;
            }
            co_await handle_message_send(req, **service);
        });
}
} // namespace cnetboot::chat::detail
