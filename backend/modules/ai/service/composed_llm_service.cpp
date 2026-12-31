module cnetboot.ai.service.composed_llm_service;

import std;
import cnetmod.ai;
import cnetmod.application.chat_model_composition;
import cnetmod.application.components;
import cnetmod.core.log;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.error;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_service;
import cnetboot.ai.service.provider_dialect;
import cnetboot.ai.service.stream_bridge;

namespace cnetboot::ai {
namespace {

using framework_error = cnetboot::framework::error::error_code;
namespace config = cnetboot::framework::config;

[[nodiscard]] auto completion_of(const cnetmod::ai::chat_response& response) -> llm_completion
{
    return {
        .content = std::string{response.content()},
        .reasoning_content = response.choices.empty() ? std::string{}
                                                      : response.choices.front().msg.reasoning_content,
        .tokens_in = response.token_usage.prompt_tokens,
        .tokens_out = response.token_usage.completion_tokens,
    };
}

[[nodiscard]] auto failure(const config::llm_target& target, std::string_view detail) -> framework_error
{
    logger::warn{
        "llm invocation failed: provider={} model={} detail={}",
        target.provider,
        target.model,
        detail
    };
    return framework_error::ai_request_failed;
}

} // namespace

composed_llm_service::composed_llm_service(config::llm_directory directory, llm_model_table models)
    : directory_{std::move(directory)},
      models_{std::move(models)}
{}

auto composed_llm_service::configured() const noexcept -> bool
{
    return !models_.empty() && directory_.usable();
}

auto composed_llm_service::directory() const noexcept -> const config::llm_directory&
{
    return directory_;
}

auto composed_llm_service::bind(const llm_request& request) const -> std::expected<binding, framework_error>
{
    auto target = config::resolve_llm_target(directory_, request.provider, request.model);
    if (!target)
        return std::unexpected{target.error()};
    const auto* provider = directory_.find_provider(target->provider);
    const auto found = models_.find(target->provider);
    if (provider == nullptr || found == models_.end() || !found->second)
    {
        logger::warn{"llm provider has no composed model: provider={}", target->provider};
        return std::unexpected{config::llm_unconfigured_code};
    }
    return binding{
        .target = std::move(*target),
        .provider_type = provider->type,
        .model = found->second.get(),
    };
}

auto composed_llm_service::complete(const llm_request& request)
    -> cnetmod::task<std::expected<llm_completion, framework_error>>
{
    auto bound = bind(request);
    if (!bound)
        co_return std::unexpected{bound.error()};
    auto wire = adapt_chat_request(bound->provider_type, bound->target.model, request);
    auto response = co_await bound->model->invoke(std::move(wire));
    if (!response)
        co_return std::unexpected{failure(bound->target, response.error())};
    co_return completion_of(*response);
}

auto composed_llm_service::stream_events(llm_request request) -> cnetmod::async_generator<llm_stream_event>
{
    auto bound = bind(request);
    if (!bound)
    {
        co_yield stream_error{bound.error()};
        co_return;
    }

    auto wire = adapt_chat_request(bound->provider_type, bound->target.model, request);
    auto stream = detail::bridge_model_stream(*bound->model, std::move(wire));
    while (auto raw = co_await stream.next())
    {
        if (auto* r = std::get_if<reasoning_delta>(&*raw))
            co_yield std::move(*r);
        else if (auto* c = std::get_if<content_delta>(&*raw))
            co_yield std::move(*c);
        else if (auto* done = std::get_if<llm_completion>(&*raw))
            co_yield std::move(*done);
        else if (const auto* err = std::get_if<detail::raw_stream_failure>(&*raw))
            co_yield stream_error{failure(bound->target, err->detail)};
    }
}

auto composed_llm_service::stream(const llm_request& request, const llm_delta_sink& sink)
    -> cnetmod::task<std::expected<llm_completion, framework_error>>
{
    co_return co_await llm_service::stream(request, sink);
}

void add_llm_models(
    cnetmod::application::component_collection& components,
    const config::llm_directory& directory)
{
    const cnetmod::ai::resilient_model_options resilience{
        .max_attempts_per_model = directory.resilience.attempts_per_key,
        .initial_backoff = std::chrono::milliseconds{directory.resilience.initial_backoff_ms},
        .max_backoff = std::chrono::milliseconds{directory.resilience.max_backoff_ms},
    };
    for (const auto& provider : directory.providers)
    {
        auto instances = provider.enabled_instances();
        if (instances.empty())
            continue;
        cnetmod::application::add_chat_model(
            components,
            config::llm_model_component(provider.name),
            cnetmod::application::chat_model_composition{
                .instances = std::move(instances),
                .routing = cnetmod::application::chat_model_routing::round_robin,
                .resilience = resilience,
                .fallback_to_remaining_instances = true,
            });
    }
}

auto make_llm_service(cnetmod::application::component_resolver& resolver, config::llm_directory directory)
    -> std::shared_ptr<composed_llm_service>
{
    llm_model_table models;
    for (const auto& provider : directory.providers)
    {
        if (!provider.usable())
            continue;
        models.emplace(
            provider.name,
            resolver.shared<cnetmod::ai::chat_model>(config::llm_model_component(provider.name)));
    }
    return std::make_shared<composed_llm_service>(std::move(directory), std::move(models));
}

} // namespace cnetboot::ai
