module cnetboot.chat.service.chat_service;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetboot.chat.domain.chat_domain;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.framework.audit;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_service;

namespace cnetboot::chat {
namespace {

using error_code = cnetboot::framework::error::error_code;

auto truncate_utf8(std::string_view text, std::size_t limit) -> std::string
{
    if (text.size() <= limit)
        return std::string{text};
    auto size = limit;
    while (size > 0 && (static_cast<unsigned char>(text[size]) & 0xC0) == 0x80)
        --size;
    return std::string{text.substr(0, size)};
}

auto title_from_content(std::string_view content) -> std::string
{
    const auto line_end = content.find_first_of("\r\n");
    auto line = content.substr(0, line_end == std::string_view::npos ? content.size() : line_end);
    const auto begin = line.find_first_not_of(" \t");
    if (begin == std::string_view::npos)
        return std::string{default_session_title};
    const auto end = line.find_last_not_of(" \t");
    auto title = truncate_utf8(line.substr(begin, end - begin + 1), 40);
    if (title.empty())
        return std::string{default_session_title};
    return title;
}

} // namespace

chat_service::chat_service(
    std::unique_ptr<chat_mapper> mapper,
    cnetboot::ai::llm_service& llm,
    cnetboot::framework::audit_log_service* audit,
    chat_options options)
    : mapper_{std::move(mapper)},
      llm_{&llm},
      audit_{audit}
{
    if (!mapper_)
        throw std::invalid_argument{"chat service requires a mapper"};
    if (options.history_limit == 0)
        options.history_limit = cnetboot::chat::default_history_limit;
    if (options.token_budget < 256)
        options.token_budget = cnetboot::chat::default_token_budget;
    if (options.system_prompt.size() > max_system_prompt_length)
        options.system_prompt = truncate_utf8(
            options.system_prompt,
            cnetboot::chat::max_system_prompt_length);
    options_ = std::move(options);
}

auto chat_service::assemble_context(
    const cnetboot::chat::chat_session& session,
    std::span<const cnetboot::chat::chat_message> history,
    std::string_view reference_context,
    std::string_view pending_user_content) const -> chat_context_assembly
{
    const cnetboot::chat::chat_context_options options{
        .history_limit = options_.history_limit,
        .token_budget = options_.token_budget,
        .default_system_prompt = options_.system_prompt,
    };

    auto built = cnetboot::chat::build_chat_context(
        session,
        history,
        reference_context,
        pending_user_content,
        options);
    chat_context_assembly assembled;
    assembled.trim = built.trim;
    assembled.messages.reserve(built.messages.size());
    for (auto& message : built.messages)
        assembled.messages.push_back(
            cnetboot::ai::llm_message{
                .role = std::move(message.role),
                .content = std::move(message.content)
            });
    return assembled;
}

auto chat_service::build_llm_request(
    const cnetboot::chat::chat_session& session,
    const send_message_command& request) const -> cnetmod::task<cnetboot::ai::llm_request>
{
    cnetboot::ai::llm_request result;

    const auto history = co_await mapper_->find_recent_messages(session.id, options_.history_limit);
    if (!history)
    {

        logger::warn{
            "chat history load failed: session={} error={}",
            session.id,
            static_cast<int>(history.error())
        };
    }
    const std::span<const cnetboot::chat::chat_message> window{
        history ? std::span<const cnetboot::chat::chat_message>{*history}
                : std::span<const cnetboot::chat::chat_message>{}
    };

    auto assembled = assemble_context(session, window, request.reference_context, request.content);

    const auto& trim = assembled.trim;
    if (trim.removed_messages > 0 || !trim.limit_satisfied)
    {
        if (trim.limit_satisfied)
            logger::info{
                "chat context trimmed: session={} removed_messages={} removed_tokens={} "
                "remaining_tokens={}",
                session.id,
                trim.removed_messages,
                trim.removed_tokens,
                trim.remaining_tokens
            };
        else
            logger::warn{
                "chat context over budget after trim: session={} removed_messages={} removed_tokens={} "
                "remaining_tokens={} limit_satisfied=false",
                session.id,
                trim.removed_messages,
                trim.removed_tokens,
                trim.remaining_tokens
            };
    }
    result.messages = std::move(assembled.messages);

    result.provider = request.provider.empty() ? options_.provider : request.provider;
    result.model = !request.model.empty() ? request.model
                                          : (session.model.empty() ? options_.model : session.model);
    result.temperature = session.temperature;
    result.max_tokens = options_.max_tokens;
    result.reasoning_effort = request.reasoning_effort.empty() ? options_.reasoning_effort
                                                               : request.reasoning_effort;
    result.thinking_enabled = request.thinking_enabled;
    result.thinking_budget = request.thinking_budget;
    result.service_tier = request.service_tier;
    co_return result;
}

auto chat_service::refresh_title(
    const cnetboot::chat::chat_session& session,
    std::string_view content,
    const cnetboot::framework::audit_actor& actor)
    -> cnetmod::task<std::expected<cnetboot::chat::chat_session, error_code>>
{
    auto merged = session;
    merged.title = title_from_content(content);
    const auto updated = co_await mapper_->update_session(merged);
    if (!updated)
        co_return std::unexpected{updated.error()};
    if (audit_ != nullptr)
        (void)co_await audit_->record(
            actor,
            cnetboot::framework::audit_action_update,
            "chat_session",
            200,
            std::to_string(session.id));
    co_return *updated;
}

} // namespace cnetboot::chat
