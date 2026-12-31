module;

#include <cnetmod/json_codec.hpp>

module cnetboot.chat.controller.chat_message_controller;

import cnetboot.chat.controller.chat_route_context;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.rate_limit;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.ai.domain.llm_contract;
import cnetboot.chat.domain.chat_domain;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.dto.chat_message_dto;
import cnetboot.chat.service.chat_service;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.security.current_user;
import cnetboot.framework.security.request_identity;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;
import cnetboot.framework.web.response;
import cnetboot.framework.web.sse_stream;

namespace cnetboot::chat::detail {

namespace error = cnetboot::framework::error;
namespace web = cnetboot::framework::web;

namespace {

auto to_sse_event(chat_stream_event&& event) -> web::sse_event {
  using kind = web::sse_event::kind;
  if (auto* r = std::get_if<ai::reasoning_delta>(&event))
    return {kind::reasoning, std::move(r->text)};
  if (auto* c = std::get_if<ai::content_delta>(&event))
    return {kind::delta, std::move(c->text)};
  if (auto* turn = std::get_if<chat_turn>(&event))
    return {kind::done, dto::stream_done_payload(turn->assistant_message)};
  return {kind::failure, {}, std::get<ai::stream_error>(event).code};
}

} // namespace

auto handle_message_list(chat_service& service, cnetmod::http::request_context &context)
    -> cnetmod::task<web::typed_api_result<cnetboot::chat::dto::chat_page_response<
        cnetboot::chat::dto::chat_message_response>>> {
  const auto id = web::query::path_id(web::route_parameter(context, "id"));
  if (!id)
    co_return std::unexpected{error::error_code::request_invalid_argument};

  const auto result =
      co_await service.list_messages(*id, web::query::page(web::route_query(context)));
  if (!result)
    co_return std::unexpected{result.error()};

  const auto page =
      cnetboot::chat::dto::project_chat_page(*result, [](const auto &value) {
        return cnetboot::chat::dto::project(value);
      });
  co_return page;
}

auto handle_message_send(cnetmod::http::request_context& context, chat_service& chat)
    -> cnetmod::task<void> {
  const auto id = web::query::path_id(web::route_parameter(context, "id"));
  if (!id) {
    web::respond_error(context, error::error_code::request_invalid_argument);
    co_return;
  }

  auto body =
      cnetmod::json::parse_lenient<cnetboot::chat::dto::chat_message_request>(
          co_await context.read_full_body());
  if (!body) {
    web::respond_error(context, error::error_code::request_invalid_argument);
    co_return;
  }
  auto request = dto::to_command(*body);
  if (!request) {
    web::respond_error(context, error::error_code::request_invalid_argument, request.error());
    co_return;
  }
  const auto actor = cnetboot::security::audit_actor_from(context, cnetboot::security::current_principal(context));

  if (!body->stream.value_or(true)) {
    const auto turn = co_await chat.send_message(*id, *request, actor);
    if (!turn) {
      web::respond_error(context, turn.error());
      co_return;
    }
    web::respond_json(context, dto::project(*turn));
    co_return;
  }

  const auto session = co_await chat.find_session(*id);
  if (!session) {
    web::respond_error(context, session.error());
    co_return;
  }
  co_await web::stream_sse(context,
      chat.stream_events(*id, std::move(*request), actor, *session), to_sse_event);
}

} // namespace cnetboot::chat::detail
