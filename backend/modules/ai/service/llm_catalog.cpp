module;

#include <cnetmod/json_codec.hpp>

module cnetboot.ai.service.llm_catalog;

import std;
import cnetmod.json;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.dto.llm_dto;
import cnetboot.ai.service.provider_dialect;
import cnetboot.framework.config.llm_settings;

namespace cnetboot::ai {

auto llm_catalog(const cnetboot::framework::config::llm_directory& directory)
    -> llm_catalog_snapshot
{
    return llm_catalog_snapshot{
        .configured = directory.usable(),
        .default_provider = directory.default_provider,
        .providers = cnetboot::framework::config::llm_provider_catalog(directory),
    };
}

auto llm_catalog_dto(const cnetboot::framework::config::llm_directory& directory)
    -> dto::llm_catalog_response
{
    const auto snapshot = llm_catalog(directory);
    dto::llm_catalog_response resp{
        .configured = snapshot.configured,
        .default_provider = snapshot.default_provider,
    };
    resp.providers.reserve(snapshot.providers.size());
    for (const auto& provider : snapshot.providers)
    {
        dto::llm_provider_dto item{
            .name = provider.name,
            .type = provider.type,
            .is_default = provider.is_default,
            .models = provider.models,
        };
        item.model_capabilities.reserve(provider.models.size());
        for (const auto& model : provider.models)
        {
            const auto caps = describe_model_capabilities(provider.type, model);
            item.model_capabilities.push_back({
                .model = caps.model,
                .thinking = caps.supports_thinking,
                .thinking_always_on = caps.thinking_always_on,
                .thinking_protocol = std::string{to_string(caps.protocol)},
                .supports_reasoning_effort = caps.supports_reasoning_effort,
                .supports_thinking_budget = caps.supports_thinking_budget,
                .supports_temperature = caps.supports_temperature,
                .supports_fast_mode = caps.supports_fast_mode,
                .supported_efforts = caps.supported_efforts,
                .default_thinking_budget = caps.default_thinking_budget,
            });
        }
        item.keys.reserve(provider.keys.size());
        for (const auto& key : provider.keys)
            item.keys.push_back({.name = key.name, .configured = key.configured});
        resp.providers.push_back(std::move(item));
    }
    return resp;
}

auto llm_catalog_document(
    const cnetboot::framework::config::llm_directory& directory)
    -> cnetmod::json::document
{
    return cnetmod::json::to_document(llm_catalog_dto(directory))
        .value_or(cnetmod::json::document{});
}

} // namespace cnetboot::ai
