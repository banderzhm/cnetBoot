export module cnetboot.ai.service.provider_dialect;

import std;
import cnetmod.ai;
import cnetboot.ai.domain.llm_contract;

export namespace cnetboot::ai {

struct llm_provider_dialect
{
    using describe_fn =
        std::function<llm_model_capabilities(std::string_view provider_type, std::string_view model)>;
    using adapt_fn = std::function<void(
        const llm_model_capabilities& caps,
        const llm_request& request,
        cnetmod::ai::chat_request& wire)>;

    std::string name;
    std::vector<std::string> aliases;
    describe_fn describe;
    adapt_fn adapt;
};

void register_provider_dialect(llm_provider_dialect dialect);

[[nodiscard]] auto registered_provider_dialects() -> std::vector<std::string>;

[[nodiscard]] auto describe_model_capabilities(std::string_view provider_type, std::string_view model)
    -> llm_model_capabilities;

[[nodiscard]] auto adapt_chat_request(
    std::string_view provider_type,
    std::string_view model,
    const llm_request& request) -> cnetmod::ai::chat_request;

} // namespace cnetboot::ai
