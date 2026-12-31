module;

#include <cnetmod/json_codec.hpp>

module cnetboot.chat.dto.chat_message_dto;

// DTO projection and serialization stay outside the HTTP controller layer.

import std;
import cnetboot.chat.domain.chat_domain;
import cnetmod.json;
import cnetboot.framework.time;

namespace cnetboot::chat::dto {

auto project(const cnetboot::chat::chat_message& value) -> chat_message_response
{
    chat_message_response result{
        .id = value.id,
        .sessionId = value.session_id,
        .role = value.role,
        .content = value.content,
        .model = value.model,
        .createdAt = cnetboot::framework::iso8601_utc(value.created_at),
    };
    if (value.role == cnetboot::chat::role_assistant)
    {
        result.tokensIn = value.tokens_in;
        result.tokensOut = value.tokens_out;
    }
    return result;
}

namespace {

auto normalize_context(const std::optional<cnetmod::json::raw_value>& input) -> std::optional<std::string>
{
    if (!input || input->is_null())
        return std::string{};
    if (input->is_string())
    {
        if (auto text = cnetmod::json::from_document<std::string>(*input))
            return std::move(*text);
    }
    else if (input->is_object() || input->is_array())
    {
        if ((input->is_object() && input->get_object().empty()) ||
            (input->is_array() && input->get_array().empty()))
            return std::string{};
        if (auto compact = cnetmod::json::write_document(*input))
            return std::move(*compact);
    }
    return std::nullopt;
}

} // namespace

auto to_command(const chat_message_request& body)
    -> std::expected<cnetboot::chat::validated_message, std::string>
{
    if (!body.content)
        return std::unexpected{std::string{"content must be a string"}};
    auto context = normalize_context(body.context);
    if (!context)
        return std::unexpected{std::string{"context must be a string, JSON object, or JSON array"}};
    cnetboot::chat::send_message_command command{
        .content = *body.content,
        .reference_context = std::move(*context),
        .provider = body.provider.value_or(""),
        .model = body.model.value_or(""),
        .reasoning_effort = body.reasoningEffort.value_or(""),
        .thinking_enabled = body.thinking,
        .thinking_budget = body.thinkingBudget,
        .service_tier = body.serviceTier.value_or(""),
    };
    return validated_message::make(std::move(command));
}

auto project(const cnetboot::chat::chat_turn& turn) -> chat_turn_response
{
    chat_turn_response response{.message = project(turn.assistant_message)};
    if (!turn.reasoning_content.empty())
        response.reasoning = turn.reasoning_content;
    return response;
}

auto stream_done_payload(const cnetboot::chat::chat_message& message) -> std::string
{
    return cnetmod::json::write(
        chat_stream_done_response{
            .messageId = message.id,
            .content = message.content,
            .tokensIn = message.tokens_in,
            .tokensOut = message.tokens_out,
        })
        .value_or(std::string{});
}

} // namespace cnetboot::chat::dto
