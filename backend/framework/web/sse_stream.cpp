module;

#include <cnetmod/json_codec.hpp>

module cnetboot.framework.web.sse_stream;

import std;
import cnetmod.coro.timer;
import cnetmod.json;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;

namespace cnetboot::framework::web::dto {

    struct sse_delta_dto
    {
        std::string text;
    };

} // namespace cnetboot::framework::web::dto

CNETMOD_JSON(cnetboot::framework::web::dto::sse_delta_dto,
    CNETMOD_JSON_FIELD(text))
CNETMOD_JSON(cnetboot::framework::web::sse_tool_started_dto,
    CNETMOD_JSON_FIELD(callId),
    CNETMOD_JSON_FIELD(toolName),
    CNETMOD_JSON_FIELD(sequence),
    CNETMOD_JSON_FIELD(iteration),
    CNETMOD_JSON_FIELD(arguments))
CNETMOD_JSON(cnetboot::framework::web::sse_tool_finished_dto,
    CNETMOD_JSON_FIELD(callId),
    CNETMOD_JSON_FIELD(toolName),
    CNETMOD_JSON_FIELD(sequence),
    CNETMOD_JSON_FIELD(iteration),
    CNETMOD_JSON_FIELD(arguments),
    CNETMOD_JSON_FIELD(observation),
    CNETMOD_JSON_FIELD(errorDetail),
    CNETMOD_JSON_FIELD(successful))

namespace cnetboot::framework::web {

auto sse_options_for(const cnetmod::http::request_context& context)
    -> cnetmod::http::sse_stream_options
{
    cnetmod::http::sse_stream_options options;
    const auto& budget = context.request_deadline();
    if (!budget.is_unlimited())
    {
        options.max_duration = std::max(
            std::chrono::milliseconds{1},
            std::chrono::duration_cast<std::chrono::milliseconds>(budget.remaining()));
    }
    return options;
}

void format_sse_delta_into(std::string& out, std::string_view text)
{
    out.clear();
    out.reserve(text.size() + 16);
    out.append("{\"text\":\"");
    for (const unsigned char ch : text)
    {
        switch (ch)
        {
        case '"':  out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        default:
            if (ch < 0x20U)
            {
                constexpr char hex[] = "0123456789abcdef";
                out.append("\\u00");
                out.push_back(hex[(ch >> 4U) & 0x0FU]);
                out.push_back(hex[ch & 0x0FU]);
            }
            else
            {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.append("\"}");
}

auto sse_delta_payload(std::string_view text) -> std::string
{
    std::string out;
    format_sse_delta_into(out, text);
    return out;
}

auto sse_reasoning_payload(std::string_view text) -> std::string
{
    return sse_delta_payload(text);
}

auto sse_error_payload(cnetboot::framework::error::error_code code) -> std::string
{
    return error_body_json(code);
}

sse_writer::sse_writer(cnetmod::http::sse_stream& stream) noexcept
    : stream_{&stream} {}

auto sse_writer::started() const noexcept -> bool
{


    return stream_->started();
}

auto sse_writer::begin() -> cnetmod::task<bool>
{

    co_return co_await stream_->begin();
}

auto sse_writer::write_event(std::string_view payload, std::string_view event) -> cnetmod::task<bool>
{




    co_return co_await stream_->send(payload, event);
}

auto sse_writer::delta(std::string_view text) -> cnetmod::task<bool>
{
    format_sse_delta_into(delta_buf_, text);
    co_return co_await write_event(delta_buf_, "delta");
}

auto sse_writer::reasoning(std::string_view text) -> cnetmod::task<bool>
{
    format_sse_delta_into(delta_buf_, text);
    co_return co_await write_event(delta_buf_, "reasoning");
}

auto sse_writer::tool_started(const sse_tool_started_dto& payload) -> cnetmod::task<bool>
{
    auto encoded = cnetmod::json::write(payload);
    co_return co_await write_event(encoded.value_or(std::string{"{}"}), "tool_started");
}

auto sse_writer::tool_finished(const sse_tool_finished_dto& payload) -> cnetmod::task<bool>
{
    auto encoded = cnetmod::json::write(payload);
    co_return co_await write_event(encoded.value_or(std::string{"{}"}), "tool_finished");
}

auto sse_writer::done(std::string_view payload) -> cnetmod::task<bool>
{
    co_return co_await write_event(payload, "done");
}

auto sse_writer::error(cnetboot::framework::error::error_code code) -> cnetmod::task<bool>
{
    co_return co_await write_event(sse_error_payload(code), "error");
}

auto sse_writer::error_json(std::string_view payload) -> cnetmod::task<bool>
{
    co_return co_await write_event(payload, "error");
}

auto sse_writer::finish() -> cnetmod::task<bool>
{

    co_return co_await stream_->finish();
}

auto sse_delta_callback(sse_writer& writer) -> std::function<cnetmod::task<bool>(std::string_view)>
{
    return [&writer](std::string_view delta) -> cnetmod::task<bool>
    {
        co_return co_await writer.delta(delta);
    };
}

auto sse_requested(std::string_view query) -> std::expected<bool, cnetboot::framework::error::error_code>
{
    const auto raw = cnetboot::framework::web::query::value(query, "stream");
    if (!raw || raw->empty())
        return false;
    if (*raw == "true" || *raw == "1")
        return true;
    if (*raw == "false" || *raw == "0")
        return false;
    return std::unexpected{cnetboot::framework::error::error_code::request_invalid_argument};
}

} // namespace cnetboot::framework::web
