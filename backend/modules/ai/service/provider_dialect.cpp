module cnetboot.ai.service.provider_dialect;

import std;
import cnetmod.ai;
import cnetmod.json;
import cnetboot.ai.domain.llm_contract;

namespace cnetboot::ai {
namespace {

[[nodiscard]] auto lower_ascii(std::string_view value) -> std::string
{
    std::string out(value.size(), '\0');
    std::ranges::transform(value, out.begin(), [](char ch) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    return out;
}

[[nodiscard]] auto normalize_effort(std::string_view effort) -> std::string
{
    const auto v = lower_ascii(effort);
    if (v == "off" || v == "disabled")
        return "none";
    if (v == "minimal" || v == "low" || v == "medium" || v == "high" || v == "none")
        return v;
    return {};
}

[[nodiscard]] auto normalize_service_tier(std::string_view tier) -> std::string
{
    const auto v = lower_ascii(tier);
    if (v == "fast" || v == "priority" || v == "flex" || v == "standard" || v == "default" || v == "auto")
        return v;
    return {};
}

[[nodiscard]] auto to_ai_message(const llm_message& msg) -> cnetmod::ai::message
{
    if (msg.role == "system")
        return cnetmod::ai::message::system(msg.content);
    if (msg.role == "assistant")
        return cnetmod::ai::message::model_output(msg.content);
    if (msg.role == "user")
        return cnetmod::ai::message::user(msg.content);
    return {.role = msg.role, .content = msg.content};
}

// --- OpenAI ---

auto describe_openai(std::string_view provider_type, std::string_view model) -> llm_model_capabilities
{
    return {
        .model = std::string{model},
        .provider_type = std::string{provider_type},
        .protocol = thinking_protocol::openai_reasoning,
        .supports_thinking = true,
        .supports_reasoning_effort = true,
        .supports_temperature = true,
        .supports_fast_mode = true,
        .supported_efforts = {"minimal", "low", "medium", "high"},
    };
}

void adapt_openai(const llm_model_capabilities&, const llm_request& req, cnetmod::ai::chat_request& wire)
{
    if (const auto tier = normalize_service_tier(req.service_tier); !tier.empty())
    {
        wire.set_extra_text(
            "service_tier",
            tier == "fast" ? "priority" : (tier == "standard" ? "default" : tier));
    }

    const auto effort = normalize_effort(req.reasoning_effort);
    if (req.thinking_enabled == false)
    {
        wire.max_completion_tokens = req.max_tokens;
        wire.temperature = 1.0;
        wire.set_extra_text("reasoning_effort", "minimal");
        return;
    }
    if (!effort.empty() && effort != "none")
    {
        wire.max_completion_tokens = req.max_tokens;
        wire.temperature = 1.0;
        wire.set_extra_text("reasoning_effort", effort);
    }
    else if (req.thinking_enabled == true)
    {
        wire.max_completion_tokens = req.max_tokens;
        wire.temperature = 1.0;
        wire.set_extra_text("reasoning_effort", "medium");
    }
}

// --- DeepSeek ---

auto describe_deepseek(std::string_view provider_type, std::string_view model) -> llm_model_capabilities
{
    const bool always_reason = lower_ascii(model).contains("reasoner");
    return {
        .model = std::string{model},
        .provider_type = std::string{provider_type},
        .protocol = always_reason ? thinking_protocol::deepseek_reasoner
                                  : thinking_protocol::deepseek_toggle,
        .supports_thinking = true,
        .thinking_always_on = always_reason,
        .supports_temperature = !always_reason,
    };
}

void adapt_deepseek(
    const llm_model_capabilities& caps,
    const llm_request& req,
    cnetmod::ai::chat_request& wire)
{
    if (caps.protocol == thinking_protocol::deepseek_reasoner)
    {
        wire.temperature = 1.0;
        return;
    }
    std::optional<bool> enabled = req.thinking_enabled;
    if (!enabled)
    {
        if (const auto effort = normalize_effort(req.reasoning_effort); !effort.empty())
            enabled = (effort != "none");
    }
    if (enabled)
    {
        wire.extra_body["thinking"] = cnetmod::json::object(
            {{"type", std::string{*enabled ? "enabled" : "disabled"}}});
    }
}

// --- Gemini ---

auto describe_gemini(std::string_view provider_type, std::string_view model) -> llm_model_capabilities
{
    return {
        .model = std::string{model},
        .provider_type = std::string{provider_type},
        .protocol = thinking_protocol::gemini_thinking,
        .supports_thinking = true,
        .supports_reasoning_effort = true,
        .supports_thinking_budget = true,
        .supports_temperature = true,
        .supports_fast_mode = true,
        .supported_efforts = {"none", "low", "medium", "high"},
        .default_thinking_budget = -1,
        .max_thinking_budget = 24576,
    };
}

void adapt_gemini(
    const llm_model_capabilities& caps,
    const llm_request& req,
    cnetmod::ai::chat_request& wire)
{
    if (const auto tier = normalize_service_tier(req.service_tier); !tier.empty())
    {
        wire.set_extra_text(
            "service_tier",
            tier == "fast" ? "priority" : (tier == "standard" ? "default" : tier));
    }

    auto set_budget = [&](int budget) {
        wire.extra_body["google"] = cnetmod::json::object({
            {"thinking_config",
                cnetmod::json::object({
                    {"thinking_budget", budget},
                    {"include_thoughts", budget != 0},
                })},
        });
    };

    if (req.thinking_budget)
        return set_budget(std::clamp(*req.thinking_budget, -1, caps.max_thinking_budget));
    if (req.thinking_enabled == false)
        return set_budget(0);
    if (const auto effort = normalize_effort(req.reasoning_effort); !effort.empty())
        wire.set_extra_text("reasoning_effort", effort == "minimal" ? std::string{"low"} : effort);
    else if (req.thinking_enabled == true)
        wire.set_extra_text("reasoning_effort", "medium");
}

// --- Claude ---

auto describe_claude(std::string_view provider_type, std::string_view model) -> llm_model_capabilities
{
    return {
        .model = std::string{model},
        .provider_type = std::string{provider_type},
        .protocol = thinking_protocol::claude_thinking,
        .supports_thinking = true,
        .supports_reasoning_effort = true,
        .supports_thinking_budget = true,
        .supports_temperature = true,
        .supports_fast_mode = true,
        .supported_efforts = {"none", "low", "medium", "high"},
        .default_thinking_budget = 4096,
        .min_thinking_budget = 1024,
        .max_thinking_budget = 32768,
    };
}

void adapt_claude(
    const llm_model_capabilities& caps,
    const llm_request& req,
    cnetmod::ai::chat_request& wire)
{
    if (const auto tier = normalize_service_tier(req.service_tier); !tier.empty())
    {
        if (tier == "fast" || tier == "priority")
            wire.set_extra_text("speed", "fast");
        else if (tier == "standard" || tier == "default")
            wire.set_extra_text("speed", "standard");
    }

    const auto effort = normalize_effort(req.reasoning_effort);
    const bool disabled = req.thinking_enabled == false || effort == "none" ||
        (req.thinking_budget && *req.thinking_budget <= 0);
    const bool enabled = !disabled &&
        (req.thinking_enabled == true || (req.thinking_budget && *req.thinking_budget > 0) ||
            !effort.empty());

    if (disabled)
    {
        wire.extra_body["thinking"] = cnetmod::json::object({{"type", std::string{"disabled"}}});
        return;
    }
    if (!enabled)
        return;

    const int raw_budget = req.thinking_budget.value_or(
        effort == "minimal" || effort == "low" ? 1024
            : effort == "high"                 ? 16384
                                               : caps.default_thinking_budget);
    const int budget = std::clamp(raw_budget, caps.min_thinking_budget, caps.max_thinking_budget);

    wire.extra_body["thinking"] = cnetmod::json::object({
        {"type", std::string{"enabled"}},
        {"budget_tokens", budget},
    });
    wire.temperature = 1.0;
    wire.max_tokens = std::max(wire.max_tokens, budget + 1024);
}

// --- Generic OpenAI-compatible fallback ---

auto describe_passthrough(std::string_view provider_type, std::string_view model) -> llm_model_capabilities
{
    return {
        .model = std::string{model},
        .provider_type = std::string{provider_type},
        .protocol = thinking_protocol::passthrough,
        .supports_reasoning_effort = true,
        .supported_efforts = {"low", "medium", "high"},
    };
}

void adapt_passthrough(
    const llm_model_capabilities&,
    const llm_request& req,
    cnetmod::ai::chat_request& wire)
{
    if (!req.reasoning_effort.empty())
        wire.set_extra_text("reasoning_effort", req.reasoning_effort);
    if (!req.service_tier.empty())
        wire.set_extra_text("service_tier", req.service_tier);
}

// --- Dialect Registry ---

class dialect_registry
{
public:
    static auto instance() -> dialect_registry&
    {
        static dialect_registry reg;
        return reg;
    }

    void add(llm_provider_dialect dialect)
    {
        if (dialect.name.empty())
            return;
        dialect.name = lower_ascii(dialect.name);
        for (auto& alias : dialect.aliases)
            alias = lower_ascii(alias);

        auto entry = std::make_shared<const llm_provider_dialect>(std::move(dialect));
        auto current = std::atomic_load(&tables_);
        for (;;)
        {
            auto next = std::make_shared<tables>(*current);
            // Drop aliases owned by the previous revision without removing another dialect's aliases.
            if (auto old = next->canonical.find(entry->name); old != next->canonical.end())
                std::erase_if(next->lookup, [&](const auto& pair) { return pair.second == old->second; });
            next->canonical[entry->name] = entry;
            next->lookup[entry->name] = entry;
            for (const auto& alias : entry->aliases)
                if (!alias.empty())
                    next->lookup[alias] = entry;
            if (std::atomic_compare_exchange_weak(
                    &tables_,
                    &current,
                    std::shared_ptr<const tables>{std::move(next)}))
                return;
        }
    }

    [[nodiscard]] auto resolve(std::string_view type) const -> std::shared_ptr<const llm_provider_dialect>
    {
        const auto snapshot = std::atomic_load(&tables_);
        const auto it = snapshot->lookup.find(lower_ascii(type));
        return it != snapshot->lookup.end() ? it->second : fallback_;
    }

    [[nodiscard]] auto names() const -> std::vector<std::string>
    {
        const auto snapshot = std::atomic_load(&tables_);
        std::vector<std::string> out;
        out.reserve(snapshot->canonical.size());
        for (const auto& [name, _] : snapshot->canonical)
            out.push_back(name);
        return out;
    }

private:
    dialect_registry()
    {
        fallback_ = std::make_shared<llm_provider_dialect>(llm_provider_dialect{
            "openai_compatible",
            {"compatible", "custom"},
            describe_passthrough,
            adapt_passthrough
        });
        add(*fallback_);
        add({"openai", {"gpt"}, describe_openai, adapt_openai});
        add({"deepseek", {}, describe_deepseek, adapt_deepseek});
        add({"gemini", {"google"}, describe_gemini, adapt_gemini});
        add({"claude", {"anthropic"}, describe_claude, adapt_claude});
    }

    struct tables
    {
        std::map<std::string, std::shared_ptr<const llm_provider_dialect>, std::less<>> canonical, lookup;
    };
    std::shared_ptr<const tables> tables_{std::make_shared<const tables>()};
    std::shared_ptr<const llm_provider_dialect> fallback_;
};

} // namespace

void register_provider_dialect(llm_provider_dialect dialect)
{
    dialect_registry::instance().add(std::move(dialect));
}

auto registered_provider_dialects() -> std::vector<std::string>
{
    return dialect_registry::instance().names();
}

auto describe_model_capabilities(std::string_view provider_type, std::string_view model)
    -> llm_model_capabilities
{
    const auto type = provider_type.empty() ? std::string{"openai"} : lower_ascii(provider_type);
    const auto dialect = dialect_registry::instance().resolve(type);
    return (dialect && dialect->describe)
        ? dialect->describe(type, model)
        : llm_model_capabilities{.model = std::string{model}, .provider_type = type};
}

auto adapt_chat_request(std::string_view provider_type, std::string_view model, const llm_request& request)
    -> cnetmod::ai::chat_request
{
    const auto type = provider_type.empty() ? std::string{"openai"} : lower_ascii(provider_type);
    const auto dialect = dialect_registry::instance().resolve(type);
    // Resolve once so describe and adapt always come from the same revision.
    const auto caps = (dialect && dialect->describe)
        ? dialect->describe(type, model)
        : llm_model_capabilities{.model = std::string{model}, .provider_type = type};

    cnetmod::ai::chat_request wire;
    wire.model = std::string{model};
    wire.temperature = request.temperature;
    wire.max_tokens = request.max_tokens;
    wire.messages.reserve(request.messages.size());
    for (const auto& message : request.messages)
        wire.messages.push_back(to_ai_message(message));

    if (dialect && dialect->adapt)
        dialect->adapt(caps, request, wire);
    return wire;
}

} // namespace cnetboot::ai
