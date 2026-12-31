module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Typed transport projections for the chat bounded context.
 */
export module cnetboot.chat.dto.chat_session_dto;

import std;
import cnetmod.json;
import cnetboot.chat.domain.chat_domain;
import cnetboot.framework.pagination;

export namespace cnetboot::chat::dto {

struct chat_session_query
{
    std::string category;
    cnetboot::framework::pagination::page_request page;
};

struct chat_session_request
{
    std::optional<std::string> category;
    std::optional<std::string> title;
    std::optional<std::string> systemPrompt;
    std::optional<std::string> model;
    std::optional<double> temperature;
};

struct chat_session_response
{
    std::uint64_t id{};
    std::string title;
    std::string category;
    std::string systemPrompt;
    std::string model;
    double temperature{};
    std::int64_t messageCount{};
    std::optional<std::string> lastMessageAt;
    std::string createdAt;
    std::string updatedAt;
};

template <typename T> struct chat_page_response
{
    std::vector<T> items;
    std::int64_t total{};
    int page{};
    int pageSize{};
};

[[nodiscard]] auto project(const cnetboot::chat::chat_session& value)
    -> chat_session_response;

template <typename Entity, typename Projection>
[[nodiscard]] auto project_chat_page(
    const cnetboot::framework::pagination::page_result<Entity>& page,
    Projection&& projection)
    -> chat_page_response<std::invoke_result_t<Projection, const Entity&>>
{
    using result_type = std::invoke_result_t<Projection, const Entity&>;
    chat_page_response<result_type> result;
    result.items.reserve(page.items.size());
    for (const auto& item : page.items)
        result.items.push_back(std::invoke(projection, item));
    result.total = page.total;
    result.page = page.page;
    result.pageSize = page.page_size;
    return result;
}

} // namespace cnetboot::chat::dto
