module;

#include <cnetmod/json_codec.hpp>

module cnetboot.framework.web.error_response;

import std;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;

CNETMOD_JSON(
    cnetboot::framework::web::error_response,
    CNETMOD_JSON_FIELD(code),
    CNETMOD_JSON_FIELD(status),
    CNETMOD_JSON_FIELD(message),
    CNETMOD_JSON_FIELD(retryable))

namespace cnetboot::framework::web {

auto error_http_status(cnetboot::framework::error::error_code code) noexcept -> int
{
    const auto entry = cnetboot::framework::error::find(code);
    return entry ? entry->http_status : 500;
}

auto error_body(cnetboot::framework::error::error_code code) -> error_response
{
    const auto entry = cnetboot::framework::error::find(code);
    if (!entry)
        return {"500", "SYSTEM.INTERNAL_ERROR", "Unregistered error code", false};
    return {
        .code = std::to_string(entry->http_status),
        .status = std::string{entry->name},
        .message = std::string{entry->default_message},
        .retryable = entry->retryable,
    };
}

auto error_body_with_message(cnetboot::framework::error::error_code code, std::string_view detail_message)
    -> error_response
{
    auto body = error_body(code);
    if (!detail_message.empty())
        body.message = detail_message;
    return body;
}

namespace {

auto encode(error_response body) -> std::string
{
    auto result = cnetmod::json::write(body);
    if (result)
        return std::move(*result);
    return {};
}

} // namespace

auto error_body_json(cnetboot::framework::error::error_code code) -> std::string
{
    return encode(error_body(code));
}

auto error_body_json(cnetboot::framework::error::error_code code, std::string_view detail_message)
    -> std::string
{
    return encode(error_body_with_message(code, detail_message));
}

void respond_error(cnetmod::http::request_context& context, cnetboot::framework::error::error_code code)
{
    if (code == cnetboot::framework::error::error_code::system_commit_unknown)
        context.scope().bind(std::make_shared<commit_unknown_marker>());
    context.json(error_http_status(code), error_body_json(code));
}

void respond_error(
    cnetmod::http::request_context& context,
    cnetboot::framework::error::error_code code,
    std::string_view detail_message)
{
    if (code == cnetboot::framework::error::error_code::system_commit_unknown)
        context.scope().bind(std::make_shared<commit_unknown_marker>());
    context.json(error_http_status(code), error_body_json(code, detail_message));
}

void respond_custom_error(
    cnetmod::http::request_context& context,
    int http_status,
    std::string_view status_code,
    std::string_view message,
    bool retryable)
{
    context.json(
        http_status,
        encode(
            error_response{
                .code = std::to_string(http_status),
                .status = std::string{status_code},
                .message = std::string{message},
                .retryable = retryable,
            }));
}

auto error_registry_body() -> error_registry_response
{
    error_registry_response result;
    const auto registry = cnetboot::framework::error::registry();
    result.errors.reserve(registry.size());
    for (const auto& entry : registry)
    {
        result.errors.push_back({
            .status = std::string{entry.name},
            .httpStatus = entry.http_status,
            .message = std::string{entry.default_message},
            .owner = std::string{entry.owner},
            .category = std::string{entry.category},
            .retryable = entry.retryable,
            .exposable = entry.exposable,
            .deprecated = entry.deprecated,
        });
    }
    return result;
}

} // namespace cnetboot::framework::web
