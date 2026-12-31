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

    static auto service(chat_service& instance) -> chat_service&
    {
        return instance;
    }
    static auto actor(cnetmod::http::request_context& req)
    {
        return security::audit_actor_from(req, security::current_principal(req));
    }
    static constexpr auto create = &chat_service::create_command;
    static constexpr auto patch = &chat_service::patch_command;
    static auto query(framework::pagination::page_request page_request, std::string category)
        -> dto::chat_session_query
    {
        return {std::move(category), page_request};
    }
    static auto project(const chat_session& row)
    {
        return dto::project(row);
    }
    static auto project_page(const framework::pagination::page_result<chat_session>& rows)
    {
        return dto::project_chat_page(rows, project);
    }
};

} // namespace cnetboot::chat::detail
