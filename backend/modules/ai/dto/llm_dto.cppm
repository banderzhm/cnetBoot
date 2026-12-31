module;

#include <cnetmod/json.hpp>

/**
 * @brief Response DTOs for the AI provider and model catalog API.
 */
export module cnetboot.ai.dto.llm_dto;

import std;
import cnetmod.json;

export namespace cnetboot::ai::dto {

struct llm_key_dto
{
    std::string name;
    bool configured{false};
};

struct llm_model_capability_dto
{
    std::string model;
    bool thinking{false};
    bool thinking_always_on{false};
    std::string thinking_protocol;
    bool supports_reasoning_effort{false};
    bool supports_thinking_budget{false};
    bool supports_temperature{true};
    bool supports_fast_mode{false};
    std::vector<std::string> supported_efforts;
    int default_thinking_budget{0};
};

struct llm_provider_dto
{
    std::string name;
    std::string type;
    bool is_default{false};
    std::vector<std::string> models;
    std::vector<llm_model_capability_dto> model_capabilities;
    std::vector<llm_key_dto> keys;
};

struct llm_catalog_response
{
    bool configured{false};
    std::string default_provider;
    std::vector<llm_provider_dto> providers;
};

} // namespace cnetboot::ai::dto

CNETMOD_JSON(cnetboot::ai::dto::llm_key_dto, CNETMOD_JSON_FIELD(name), CNETMOD_JSON_FIELD(configured))

CNETMOD_JSON(
    cnetboot::ai::dto::llm_model_capability_dto,
    CNETMOD_JSON_FIELD(model),
    CNETMOD_JSON_FIELD(thinking),
    CNETMOD_JSON_FIELD(thinking_always_on),
    CNETMOD_JSON_FIELD(thinking_protocol),
    CNETMOD_JSON_FIELD(supports_reasoning_effort),
    CNETMOD_JSON_FIELD(supports_thinking_budget),
    CNETMOD_JSON_FIELD(supports_temperature),
    CNETMOD_JSON_FIELD(supports_fast_mode),
    CNETMOD_JSON_FIELD(supported_efforts),
    CNETMOD_JSON_FIELD(default_thinking_budget))

CNETMOD_JSON(
    cnetboot::ai::dto::llm_provider_dto,
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(type),
    ::cnetmod::json::field("default", &_cnetmod_json_type::is_default),
    CNETMOD_JSON_FIELD(models),
    CNETMOD_JSON_FIELD(model_capabilities),
    CNETMOD_JSON_FIELD(keys))

CNETMOD_JSON(
    cnetboot::ai::dto::llm_catalog_response,
    CNETMOD_JSON_FIELD(configured),
    CNETMOD_JSON_FIELD(default_provider),
    CNETMOD_JSON_FIELD(providers))
