import std;
import cnetmod.coro.task;
import cnetmod.coro.generator;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_service;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.chat.dto.chat_message_dto;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.service.chat_service;
import cnetboot.framework.audit;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

namespace {
using namespace cnetboot::chat;
namespace ai = cnetboot::ai;
using code = cnetboot::framework::error::error_code;
template <class T>
using result = cnetmod::task<std::expected<T, code>>;
template <class T>
using page = cnetboot::framework::pagination::page_result<T>;

struct model final : ai::llm_service
{
    auto complete(const ai::llm_request&) -> result<ai::llm_completion> override
    {
        co_return ai::llm_completion{.content = "reply"};
    }
};

struct history final : chat_mapper
{
    int reads{};
    int writes{};
    auto find_session(std::uint64_t id) -> result<std::optional<chat_session>> override
    {
        ++reads;
        if (id != 7)
            co_return std::optional<chat_session>{};
        co_return std::optional{chat_session{.id = id, .title = "topic"}};
    }
    auto create_session(const chat_session& row) -> result<chat_session> override
    {
        co_return row;
    }
    auto update_session(const chat_session& row) -> result<chat_session> override
    {
        co_return row;
    }
    auto remove_session(std::uint64_t) -> result<void> override
    {
        co_return std::expected<void, code>{};
    }
    auto find_session_page(const chat_session_filter&) -> result<page<chat_session>> override
    {
        co_return page<chat_session>{};
    }
    auto append_message(const chat_message& row) -> result<chat_message> override
    {
        ++writes;
        co_return row;
    }
    auto find_message_page(std::uint64_t, const pagination::page_request&)
        -> result<page<chat_message>> override
    {
        co_return page<chat_message>{.items = {chat_message{.content = "previous"}}, .total = 1};
    }
    auto find_recent_messages(std::uint64_t, std::size_t) -> result<std::vector<chat_message>> override
    {
        co_return std::vector<chat_message>{};
    }
};

auto check() -> cnetmod::task<int>
{
    model llm;
    auto data = std::make_unique<history>();
    auto& rows = *data;
    chat_service chat{std::move(data), llm, nullptr, {}};
    auto invalid = co_await chat.submit_message(7, {}, {});
    if (invalid || invalid.error().code != code::request_invalid_argument ||
        invalid.error().detail.empty() || rows.reads != 0)
        co_return 1;

    dto::chat_message_request request;
    request.content = "hello";
    auto absent = co_await chat.submit_message(8, request, {});
    if (absent || absent.error().code != code::chat_session_not_found || rows.writes)
        co_return 2;

    auto response = co_await chat.submit_message(7, request, {});
    if (!response || rows.reads != 2)
        co_return 3;
    auto* stream = std::get_if<cnetmod::async_generator<chat_stream_event>>(&*response);
    if (!stream)
        co_return 4;
    auto delta = co_await stream->next();
    auto done = co_await stream->next();
    if (!delta || !std::holds_alternative<ai::content_delta>(*delta) || !done ||
        !std::holds_alternative<chat_turn>(*done) || rows.reads != 2 || rows.writes != 2)
        co_return 5;
    if (co_await stream->next())
        co_return 6;

    request.stream = false;
    auto single = co_await chat.submit_message(7, request, {});
    if (!single || rows.writes != 4)
        co_return 7;
    auto* turn = std::get_if<dto::chat_turn_response>(&*single);
    if (!turn || turn->message.content != "reply")
        co_return 8;
    auto messages = co_await chat.message_page(7, {});
    if (!messages || messages->total != 1 || messages->items.size() != 1 ||
        messages->items.front().content != "previous")
        co_return 9;
    co_return 0;
}
} // namespace

int main()
{
    return cnetmod::sync_wait(check());
}
