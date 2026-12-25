
module cnetboot.ai.service.llm_catalog;

import std;
import cnetmod.json;
import cnetboot.framework.config.llm_settings;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.model.provider_dialect;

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

auto llm_catalog_document(
    const cnetboot::framework::config::llm_directory& directory)
    -> cnetmod::json::document
{
    const auto snapshot = llm_catalog(directory);
    auto providers = cnetmod::json::array();
    for (const auto& provider : snapshot.providers)
    {
        auto models = cnetmod::json::array();
        auto capabilities = cnetmod::json::array();
        for (const auto& model : provider.models)
        {
            models.get_array().emplace_back(model);
            const auto caps = describe_model_capabilities(provider.type, model);
            auto efforts = cnetmod::json::array();
            for (const auto& effort : caps.supported_efforts)
                efforts.get_array().emplace_back(effort);
            capabilities.get_array().push_back(cnetmod::json::object({
                {"model", caps.model},
                {"thinking", caps.supports_thinking},
                {"thinking_always_on", caps.thinking_always_on},
                {"thinking_protocol", std::string{to_string(caps.protocol)}},
                {"supports_reasoning_effort", caps.supports_reasoning_effort},
                {"supports_thinking_budget", caps.supports_thinking_budget},
                {"supports_temperature", caps.supports_temperature},
                {"supports_fast_mode", caps.supports_fast_mode},
                {"supported_efforts", std::move(efforts)},
                {"default_thinking_budget", caps.default_thinking_budget},
            }));
        }
        auto keys = cnetmod::json::array();
        for (const auto& key : provider.keys)
            keys.get_array().push_back(cnetmod::json::object(
                {{"name", key.name}, {"configured", key.configured}}));
        providers.get_array().push_back(cnetmod::json::object({
            {"name", provider.name},
            {"type", provider.type},
            {"default", provider.is_default},
            {"models", std::move(models)},
            {"model_capabilities", std::move(capabilities)},
            {"keys", std::move(keys)},
        }));
    }
    return cnetmod::json::object({
        {"configured", snapshot.configured},
        {"default_provider", snapshot.default_provider},
        {"providers", std::move(providers)},
    });
}

} // namespace cnetboot::ai
