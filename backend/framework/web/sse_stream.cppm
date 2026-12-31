export module cnetboot.framework.web.sse_stream;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.query;

export namespace cnetboot::framework::web {

struct sse_tool_started_dto
{
    std::string callId;
    std::string toolName;
    std::size_t sequence{};
    std::size_t iteration{};
    std::string arguments;
};

struct sse_tool_finished_dto
{
    std::string callId;
    std::string toolName;
    std::size_t sequence{};
    std::size_t iteration{};
    std::string arguments;
    std::string observation;
    std::string errorDetail;
    bool successful{};
};

void format_sse_delta_into(std::string& out, std::string_view text);

[[nodiscard]] auto sse_delta_payload(std::string_view text) -> std::string;

[[nodiscard]] auto sse_error_payload(cnetboot::framework::error::error_code code) -> std::string;

class sse_writer
{
public:
    explicit sse_writer(cnetmod::http::sse_stream& stream) noexcept;

    [[nodiscard]] auto started() const noexcept -> bool;

    auto begin() -> cnetmod::task<bool>;

    auto delta(std::string_view text) -> cnetmod::task<bool>;

    auto reasoning(std::string_view text) -> cnetmod::task<bool>;

    auto tool_started(const sse_tool_started_dto& payload) -> cnetmod::task<bool>;

    auto tool_finished(const sse_tool_finished_dto& payload) -> cnetmod::task<bool>;

    auto done(std::string_view payload) -> cnetmod::task<bool>;

    auto error(cnetboot::framework::error::error_code code) -> cnetmod::task<bool>;

    auto error_json(std::string_view payload) -> cnetmod::task<bool>;

    auto finish() -> cnetmod::task<bool>;

private:
    auto write_event(std::string_view payload, std::string_view event) -> cnetmod::task<bool>;

    cnetmod::http::sse_stream* stream_;
    std::string delta_buf_;
};

// Each producer supplies its event mapping. The transport owns framing and termination.
struct sse_event
{
    enum class kind
    {
        delta,
        reasoning,
        done,
        failure
    };
    kind type;
    std::string payload;
    error::error_code code{};
};

template <class Writer, class Event, class Project>
auto write_sse_events(Writer& writer, cnetmod::async_generator<Event>& events, Project project)
    -> cnetmod::task<void>
{
    if (!co_await writer.begin())
        co_return;
    while (auto item = co_await events.next())
    {
        const auto event = project(std::move(*item));
        switch (event.type)
        {
            case sse_event::kind::delta:
                if (!co_await writer.delta(event.payload))
                    co_return;
                break;
            case sse_event::kind::reasoning:
                if (!co_await writer.reasoning(event.payload))
                    co_return;
                break;
            case sse_event::kind::done:
                (void)co_await writer.done(event.payload);
                (void)co_await writer.finish();
                co_return;
            case sse_event::kind::failure:
                (void)co_await writer.error(event.code);
                (void)co_await writer.finish();
                co_return;
        }
    }
    (void)co_await writer.finish();
}

template <class Event, class Project>
auto stream_sse(
    cnetmod::http::request_context& request,
    cnetmod::async_generator<Event> events,
    Project project) -> cnetmod::task<void>
{
    co_await request.with_sse(
        [&](cnetmod::http::request_context&, cnetmod::http::sse_stream& stream) -> cnetmod::task<void> {
            sse_writer writer{stream};
            co_await write_sse_events(writer, events, std::move(project));
        });
}

[[nodiscard]] auto sse_requested(std::string_view query)
    -> std::expected<bool, cnetboot::framework::error::error_code>;

} // namespace cnetboot::framework::web
