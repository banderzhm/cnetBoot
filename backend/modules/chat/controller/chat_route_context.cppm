module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.chat.controller.chat_route_context;

import std;
import cnetboot.framework.pagination;
import cnetboot.framework.security.current_user;
import cnetboot.framework.security.request_identity;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.chat.domain.chat_domain;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.service.chat_service;
import cnetboot.framework.error;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
export import cnetboot.framework.web.request_service;

export namespace cnetboot::chat {

using chat_service_resolver = cnetboot::framework::web::request_service<std::unique_ptr<chat_service>>;

} // namespace cnetboot::chat

export namespace cnetboot::chat::detail {

struct session_resource
{
    using body = dto::chat_session_request;
    using item = dto::chat_session_response;
    using page = dto::chat_page_response<item>;
    static constexpr auto name = "ChatSession";
    static constexpr auto path = "/api/v1/chat/sessions";
    static constexpr auto tag = "chat";
    static constexpr auto permissions = "chat:session";
    static constexpr auto filter = "category";
    static constexpr auto create_summary = "Create a new chat session";
    static constexpr auto list_summary = "List chat sessions with pagination";
    static constexpr auto read_summary = "Get a chat session by ID";
    static constexpr auto update_summary = "Update a chat session";
    static constexpr auto delete_summary = "Delete a chat session";

    static constexpr auto insert = &chat_service::create_session;
    static constexpr auto select = &chat_service::list_sessions;
    static constexpr auto find = &chat_service::find_session;
    static constexpr auto update = &chat_service::update_session;
    static constexpr auto erase = &chat_service::remove_session;

    static auto service(chat_service& instance) -> chat_service& { return instance; }
    static auto actor(cnetmod::http::request_context& req)
    {
        return security::audit_actor_from(req, security::current_principal(req));
    }
    static auto create(const body& v) -> chat_session_create_request
    {
        return {.category = v.category.value_or(""), .title = v.title.value_or(""),
            .system_prompt = v.systemPrompt.value_or(""), .model = v.model.value_or(""),
            .temperature = v.temperature.value_or(default_temperature), .has_temperature = v.temperature.has_value()};
    }
    static auto patch(const body& v) -> chat_session_patch
    {
        return {.has_title = v.title.has_value(), .has_system_prompt = v.systemPrompt.has_value(),
            .has_model = v.model.has_value(), .has_temperature = v.temperature.has_value(),
            .title = v.title.value_or(""), .system_prompt = v.systemPrompt.value_or(""),
            .model = v.model.value_or(""), .temperature = v.temperature.value_or(default_temperature)};
    }
    static auto query(framework::pagination::page_request page_request, std::string category)
        -> chat_session_query { return {std::move(category), page_request}; }
    static auto project(const chat_session& row) { return dto::project(row); }
    static auto project_page(const framework::pagination::page_result<chat_session>& rows)
    {
        return dto::project_chat_page(rows, project);
    }
};

} // namespace cnetboot::chat::detail
