module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Typed transport projections for the chat bounded context.
 */
export module cnetboot.chat.dto.chat_message_dto;

import std;
import cnetmod.json;
import cnetboot.chat.domain.chat_domain;
import cnetboot.framework.pagination;

export namespace cnetboot::chat::dto {

struct chat_message_request
{
    std::optional<std::string> content;
    std::optional<cnetmod::json::raw_value> context;
    std::optional<bool> stream;
    std::optional<std::string> provider;
    std::optional<std::string> model;
    std::optional<std::string> reasoningEffort;
    std::optional<bool> thinking;
    std::optional<int> thinkingBudget;
    std::optional<std::string> serviceTier;
};

struct chat_message_response
{
    std::uint64_t id{};
    std::uint64_t sessionId{};
    std::string role;
    std::string content;
    std::string model;
    std::string createdAt;
    std::optional<std::int64_t> tokensIn;
    std::optional<std::int64_t> tokensOut;
};

struct chat_stream_done_response
{
    std::uint64_t messageId{};
    std::string content;
    std::int64_t tokensIn{};
    std::int64_t tokensOut{};
};

struct chat_turn_response
{
    chat_message_response message;
    std::optional<std::string> reasoning;
};

[[nodiscard]] auto project(const cnetboot::chat::chat_message& value)
    -> chat_message_response;

[[nodiscard]] auto to_command(const chat_message_request& body)
    -> std::expected<cnetboot::chat::validated_message, std::string>;
[[nodiscard]] auto project(const cnetboot::chat::chat_turn& turn) -> chat_turn_response;
[[nodiscard]] auto stream_done_payload(const cnetboot::chat::chat_message& message) -> std::string;

} // namespace cnetboot::chat::dto
