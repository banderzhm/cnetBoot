module cnetboot.chat.service.chat_service;

import std;
import cnetboot.chat.dto.chat_session_dto;
import cnetboot.chat.dto.chat_message_dto;
import cnetmod.coro.task;
import cnetboot.chat.domain.chat_domain;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.framework.audit;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

namespace cnetboot::chat {
namespace {

using error_code = cnetboot::framework::error::error_code;

auto too_long(std::string_view value, std::size_t limit) noexcept -> bool
{
    return value.size() > limit;
}

} // namespace

auto chat_service::create_command(const dto::chat_session_request& v) -> chat_session_create_request
{
    return {
        .category = v.category.value_or(""),
        .title = v.title.value_or(""),
        .system_prompt = v.systemPrompt.value_or(""),
        .model = v.model.value_or(""),
        .temperature = v.temperature.value_or(default_temperature),
        .has_temperature = v.temperature.has_value()
    };
}

auto chat_service::patch_command(const dto::chat_session_request& v) -> chat_session_patch
{
    return {
        .has_title = v.title.has_value(),
        .has_system_prompt = v.systemPrompt.has_value(),
        .has_model = v.model.has_value(),
        .has_temperature = v.temperature.has_value(),
        .title = v.title.value_or(""),
        .system_prompt = v.systemPrompt.value_or(""),
        .model = v.model.value_or(""),
        .temperature = v.temperature.value_or(default_temperature)
    };
}

auto chat_service::create_session(
    const chat_session_create_request& request,
    const cnetboot::framework::audit_actor& actor)
    -> cnetmod::task<std::expected<cnetboot::chat::chat_session, error_code>>
{
    if (too_long(request.title, max_session_title_length) ||
        too_long(request.system_prompt, cnetboot::chat::max_system_prompt_length) ||
        too_long(request.model, max_model_length))
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto category = cnetboot::chat::normalize_category(request.category);
    if (!category)
        co_return std::unexpected{error_code::category_invalid};
    if (request.has_temperature && !cnetboot::chat::normalize_temperature(request.temperature))
        co_return std::unexpected{error_code::request_invalid_argument};

    cnetboot::chat::chat_session value;
    value.owner_id = actor.user_id;
    value.category = *category;
    value.title = request.title.empty() ? std::string{default_session_title} : request.title;
    value.system_prompt = request.system_prompt;
    value.model = request.model;
    value.temperature = request.has_temperature ? request.temperature : cnetboot::chat::default_temperature;

    const auto created = co_await mapper_->create_session(value);
    if (!created)
        co_return std::unexpected{created.error()};
    if (audit_ != nullptr)
        (void)co_await audit_->record(
            actor,
            cnetboot::framework::audit_action_create,
            "chat_session",
            200,
            std::to_string(created->id));
    co_return *created;
}

auto chat_service::list_sessions(const dto::chat_session_query& query)
    -> cnetmod::task<std::expected<pagination::page_result<cnetboot::chat::chat_session>, error_code>>
{
    chat_session_filter filter{query.category, pagination::normalize(query.page)};
    if (!filter.category.empty())
    {
        const auto category = cnetboot::chat::normalize_category(filter.category);
        if (!category)
            co_return std::unexpected{error_code::category_invalid};
        filter.category = *category;
    }
    co_return co_await mapper_->find_session_page(filter);
}

auto chat_service::find_session(std::uint64_t id)
    -> cnetmod::task<std::expected<cnetboot::chat::chat_session, error_code>>
{
    const auto found = co_await mapper_->find_session(id);
    if (!found)
        co_return std::unexpected{found.error()};
    if (!found->has_value())
        co_return std::unexpected{error_code::chat_session_not_found};
    co_return **found;
}

auto chat_service::update_session(
    std::uint64_t id,
    const chat_session_patch& patch,
    const cnetboot::framework::audit_actor& actor)
    -> cnetmod::task<std::expected<cnetboot::chat::chat_session, error_code>>
{
    const auto current = co_await mapper_->find_session(id);
    if (!current)
        co_return std::unexpected{current.error()};
    if (!current->has_value())
        co_return std::unexpected{error_code::chat_session_not_found};

    auto merged = current->value();
    if (patch.has_title)
    {
        if (too_long(patch.title, max_session_title_length))
            co_return std::unexpected{error_code::request_invalid_argument};
        merged.title = patch.title.empty() ? std::string{default_session_title} : patch.title;
    }
    if (patch.has_system_prompt)
    {
        if (too_long(patch.system_prompt, cnetboot::chat::max_system_prompt_length))
            co_return std::unexpected{error_code::request_invalid_argument};
        merged.system_prompt = patch.system_prompt;
    }
    if (patch.has_model)
    {
        if (too_long(patch.model, max_model_length))
            co_return std::unexpected{error_code::request_invalid_argument};
        merged.model = patch.model;
    }
    if (patch.has_temperature)
    {
        const auto temperature = cnetboot::chat::normalize_temperature(patch.temperature);
        if (!temperature)
            co_return std::unexpected{error_code::request_invalid_argument};
        merged.temperature = *temperature;
    }

    const auto updated = co_await mapper_->update_session(merged);
    if (!updated)
        co_return std::unexpected{updated.error()};
    if (audit_ != nullptr)
        (void)co_await audit_->record(
            actor,
            cnetboot::framework::audit_action_update,
            "chat_session",
            200,
            std::to_string(id));
    co_return *updated;
}

auto chat_service::remove_session(std::uint64_t id, const cnetboot::framework::audit_actor& actor)
    -> cnetmod::task<std::expected<void, error_code>>
{
    const auto removed = co_await mapper_->remove_session(id);
    if (!removed)
        co_return std::unexpected{removed.error()};
    if (audit_ != nullptr)
        (void)co_await audit_->record(
            actor,
            cnetboot::framework::audit_action_delete,
            "chat_session",
            200,
            std::to_string(id));
    co_return std::expected<void, error_code>{};
}

auto chat_service::list_messages(std::uint64_t session_id, const pagination::page_request& page)
    -> cnetmod::task<std::expected<pagination::page_result<cnetboot::chat::chat_message>, error_code>>
{
    const auto session = co_await mapper_->find_session(session_id);
    if (!session)
        co_return std::unexpected{session.error()};
    if (!session->has_value())
        co_return std::unexpected{error_code::chat_session_not_found};
    co_return co_await mapper_->find_message_page(session_id, pagination::normalize(page));
}

auto chat_service::message_page(std::uint64_t session_id, pagination::page_request page)
    -> cnetmod::task<std::expected<dto::chat_page_response<dto::chat_message_response>, error_code>>
{
    auto messages = co_await list_messages(session_id, page);
    if (!messages)
        co_return std::unexpected{messages.error()};
    co_return dto::project_chat_page(*messages, [](const chat_message& row) { return dto::project(row); });
}

auto chat_service::submit_message(
    std::uint64_t session_id,
    dto::chat_message_request body,
    framework::audit_actor actor) -> cnetmod::task<std::expected<message_delivery, message_failure>>
{
    auto command = dto::to_command(body);
    if (!command)
        co_return std::unexpected{
            message_failure{error_code::request_invalid_argument, std::move(command.error())}
        };

    if (!body.stream.value_or(true))
    {
        auto turn = co_await send_message(session_id, *command, actor);
        if (!turn)
            co_return std::unexpected{message_failure{turn.error(), {}}};
        co_return message_delivery{dto::project(*turn)};
    }

    // Resolve the session before returning a lazy generator so errors precede the first event.
    auto session = co_await find_session(session_id);
    if (!session)
        co_return std::unexpected{message_failure{session.error(), {}}};
    co_return message_delivery{
        stream_events(session_id, std::move(*command), std::move(actor), std::move(*session))
    };
}

} // namespace cnetboot::chat
