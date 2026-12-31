module;

#include <cnetmod/json_codec.hpp>

module cnetboot.chat.dto.chat_session_dto;

// DTO projection and serialization stay outside the HTTP controller layer.

import std;
import cnetmod.json;
import cnetboot.framework.time;

namespace cnetboot::chat::dto {

auto project(const cnetboot::chat::chat_session& value) -> chat_session_response
{
    chat_session_response result{
        .id = value.id,
        .title = value.title,
        .category = value.category,
        .systemPrompt = value.system_prompt,
        .model = value.model,
        .temperature = value.temperature,
        .messageCount = value.message_count,
        .createdAt = cnetboot::framework::iso8601_utc(value.created_at),
        .updatedAt = cnetboot::framework::iso8601_utc(value.updated_at),
    };
    if (value.last_message_at != 0)
        result.lastMessageAt = cnetboot::framework::iso8601_utc(value.last_message_at);
    return result;
}

} // namespace cnetboot::chat::dto
