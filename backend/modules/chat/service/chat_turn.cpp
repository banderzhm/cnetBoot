module cnetboot.chat.service.chat_service;

import std;
import cnetmod.core.log;
import cnetmod.coro.generator;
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
} // namespace

auto chat_service::prepare_turn(
    std::uint64_t session_id,
    const validated_message& message,
    const cnetboot::framework::audit_actor& actor,
    std::optional<cnetboot::chat::chat_session> preloaded_session)
    -> cnetmod::task<std::expected<turn_plan, error_code>>
{
    if (llm_ == nullptr || !llm_->configured())
        co_return std::unexpected{error_code::upstream_unavailable};

    const auto& request = message.value();

    turn_plan plan;
    if (preloaded_session && preloaded_session->id == session_id)
    {
        plan.session = std::move(*preloaded_session);
    }
    else
    {
        const auto found = co_await mapper_->find_session(session_id);
        if (!found)
            co_return std::unexpected{found.error()};
        if (!found->has_value())
            co_return std::unexpected{error_code::chat_session_not_found};
        plan.session = found->value();
    }

    if (plan.session.message_count == 0 &&
        (plan.session.title.empty() || plan.session.title == default_session_title))
    {
        const auto refreshed = co_await refresh_title(plan.session, request.content, actor);
        if (!refreshed)
            co_return std::unexpected{refreshed.error()};
        plan.session = *refreshed;
    }

    plan.request = co_await build_llm_request(plan.session, request);

    cnetboot::chat::chat_message user;
    user.session_id = session_id;
    user.role = std::string{cnetboot::chat::role_user};
    user.content = request.content;
    const auto appended = co_await mapper_->append_message(user);
    if (!appended)
        co_return std::unexpected{appended.error()};
    plan.user_message = *appended;
    if (audit_ != nullptr)
        (void)co_await audit_->record(
            actor,
            cnetboot::framework::audit_action_create,
            "chat_message",
            200,
            std::to_string(session_id));
    co_return plan;
}

auto chat_service::finish_turn(
    const turn_plan& plan,
    std::string content,
    std::string reasoning_content,
    int tokens_in,
    int tokens_out) -> cnetmod::task<std::expected<chat_turn, error_code>>
{
    cnetboot::chat::chat_message assistant;
    assistant.session_id = plan.session.id;
    assistant.role = std::string{cnetboot::chat::role_assistant};
    assistant.content = std::move(content);
    assistant.model = plan.request.model;
    assistant.tokens_in = tokens_in;
    assistant.tokens_out = tokens_out;

    const auto appended = co_await mapper_->append_message(assistant);
    if (!appended)
        co_return std::unexpected{appended.error()};

    chat_turn turn;
    turn.user_message = plan.user_message;
    turn.assistant_message = *appended;
    turn.reasoning_content = std::move(reasoning_content);
    co_return turn;
}

auto chat_service::send_message(
    std::uint64_t session_id,
    const validated_message& request,
    const cnetboot::framework::audit_actor& actor) -> cnetmod::task<std::expected<chat_turn, error_code>>
{
    auto plan = co_await prepare_turn(session_id, request, actor);
    if (!plan)
        co_return std::unexpected{plan.error()};

    const auto completion = co_await llm_->complete(plan->request);
    if (!completion)
    {

        logger::warn{
            "chat completion failed: session={} error={}",
            session_id,
            static_cast<int>(completion.error())
        };
        co_return std::unexpected{completion.error()};
    }
    co_return co_await finish_turn(
        *plan,
        completion->content,
        completion->reasoning_content,
        completion->tokens_in,
        completion->tokens_out);
}

auto chat_service::stream_message(
    std::uint64_t session_id,
    const validated_message& request,
    const cnetboot::framework::audit_actor& actor,
    const chat_delta_sink& sink) -> cnetmod::task<std::expected<chat_turn, error_code>>
{
    auto plan = co_await prepare_turn(session_id, request, actor);
    if (!plan)
        co_return std::unexpected{plan.error()};

    const auto completion = co_await llm_->stream(plan->request, sink);
    if (!completion)
    {
        logger::warn{
            "chat stream failed: session={} error={}",
            session_id,
            static_cast<int>(completion.error())
        };
        co_return std::unexpected{completion.error()};
    }
    co_return co_await finish_turn(
        *plan,
        completion->content,
        completion->reasoning_content,
        completion->tokens_in,
        completion->tokens_out);
}

auto chat_service::stream_events(
    std::uint64_t session_id,
    validated_message request,
    cnetboot::framework::audit_actor actor,
    std::optional<cnetboot::chat::chat_session> preloaded_session)
    -> cnetmod::async_generator<chat_stream_event>
{
    auto plan = co_await prepare_turn(session_id, request, actor, std::move(preloaded_session));
    if (!plan)
    {
        co_yield cnetboot::ai::stream_error{plan.error()};
        co_return;
    }

    auto events = llm_->stream_events(plan->request);
    while (auto event = co_await events.next())
    {
        if (auto* r = std::get_if<cnetboot::ai::reasoning_delta>(&*event))
        {
            co_yield std::move(*r);
        }
        else if (auto* c = std::get_if<cnetboot::ai::content_delta>(&*event))
        {
            co_yield std::move(*c);
        }
        else if (auto* done = std::get_if<cnetboot::ai::llm_completion>(&*event))
        {
            auto turn = co_await finish_turn(
                *plan,
                std::move(done->content),
                std::move(done->reasoning_content),
                done->tokens_in,
                done->tokens_out);
            if (turn)
                co_yield std::move(*turn);
            else
                co_yield cnetboot::ai::stream_error{turn.error()};
            co_return;
        }
        else if (const auto* err = std::get_if<cnetboot::ai::stream_error>(&*event))
        {
            logger::warn{
                "chat stream failed: session={} error={}",
                session_id,
                static_cast<int>(err->code)
            };
            co_yield *err;
            co_return;
        }
    }
}

} // namespace cnetboot::chat
