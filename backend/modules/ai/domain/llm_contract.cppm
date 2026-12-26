
export module cnetboot.ai.domain.llm_contract;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;

export namespace cnetboot::ai {


struct llm_message
{
    std::string role;    ///< system / user / assistant
    std::string content;
};


struct llm_request
{
    std::vector<llm_message> messages;
    std::string tenant_id;
    std::string provider;
    std::string model;
    double temperature{0.2};
    int max_tokens{1024};
    std::string reasoning_effort;
    std::optional<bool> thinking_enabled;
    std::optional<int> thinking_budget;
    std::string service_tier;
};


struct llm_completion
{
    std::string content;
    std::string reasoning_content;
    int tokens_in{};
    int tokens_out{};
};


enum class thinking_protocol
{
    none,
    openai_reasoning,
    deepseek_reasoner,
    deepseek_toggle,
    gemini_thinking,
    claude_thinking,
    passthrough,
};


[[nodiscard]] constexpr auto to_string(thinking_protocol protocol) noexcept
    -> std::string_view
{
    switch (protocol)
    {
    case thinking_protocol::none:              return "none";
    case thinking_protocol::openai_reasoning:  return "openai_reasoning";
    case thinking_protocol::deepseek_reasoner: return "deepseek_reasoner";
    case thinking_protocol::deepseek_toggle:   return "deepseek_toggle";
    case thinking_protocol::gemini_thinking:   return "gemini_thinking";
    case thinking_protocol::claude_thinking:   return "claude_thinking";
    case thinking_protocol::passthrough:       return "passthrough";
    }
    return "none";
}


struct llm_model_capabilities
{
    std::string model;
    std::string provider_type;
    thinking_protocol protocol{thinking_protocol::none};
    bool supports_thinking{false};
    bool thinking_always_on{false};
    bool supports_reasoning_effort{false};
    bool supports_thinking_budget{false};
    bool supports_temperature{true};
    bool supports_fast_mode{false};
    std::vector<std::string> supported_efforts;
    int default_thinking_budget{0};
    int min_thinking_budget{0};
    int max_thinking_budget{0};
};


struct reasoning_delta
{
    std::string text;
};


struct content_delta
{
    std::string text;
};


struct stream_error
{
    cnetboot::framework::error::error_code code;
};


using llm_stream_event = std::variant<
    reasoning_delta,
    content_delta,
    llm_completion,
    stream_error>;


using llm_delta_sink = std::function<cnetmod::task<bool>(std::string_view)>;

} // namespace cnetboot::ai
