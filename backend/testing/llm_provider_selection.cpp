#include <cstdlib>

import std;
import cnetmod.ai;
import cnetmod.protocol.openai;
import cnetmod.application.configuration;
import cnetmod.application.options;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.error;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_catalog;
import cnetboot.ai.service.llm_service;
import cnetboot.ai.service.composed_llm_service;
import cnetboot.ai.service.provider_dialect;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace config = cnetboot::framework::config;
namespace app_ai = cnetboot::ai;
namespace framework_ai = cnetmod::ai;

using service_table = std::map<std::string, cnetmod::application::configured_service, std::less<>>;

class checklist
{
public:
    void check(bool condition, std::string_view name)
    {
        ++total_;
        if (!condition)
            failures_.emplace_back(name);
    }

    [[nodiscard]] auto report() const -> int
    {
        for (const auto& name : failures_)
            std::println("  FAILED: {}", name);
        std::println("llm_provider_selection: {} checkpoints, {} failures", total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

[[nodiscard]] auto openai_service(
    std::string instance,
    std::string api_key = "sk-test",
    bool enabled = true) -> cnetmod::application::configured_service
{
    cnetmod::application::configured_service service;
    service.name = "openai";
    service.instance = std::move(instance);
    service.enabled = enabled;
    service.properties = cnetmod::json::object();
    service.properties["base_url"] = std::string{"https://api.example.test/v1"};
    service.properties["api_key"] = std::move(api_key);
    return service;
}

[[nodiscard]] auto services_fixture() -> service_table
{
    service_table services;
    services.emplace("openai-primary", openai_service("alpha"));
    services.emplace("openai-secondary", openai_service("beta"));
    services.emplace("deepseek-primary", openai_service("deepseek", "sk-test", false));
    return services;
}

[[nodiscard]] auto options_fixture() -> config::llm_options
{
    config::llm_options options;
    options.default_provider = "openai";
    options.default_model = "gpt-4o-mini";
    options.providers.push_back(
        config::llm_provider_options{
            .name = "openai",
            .models = {"gpt-4o-mini", "gpt-4o"},
            .keys = {
                {.name = "primary", .service = "openai-primary"},
                {.name = "secondary", .service = "openai-secondary"}
            }
        });
    options.providers.push_back(
        config::llm_provider_options{
            .name = "deepseek",
            .models = {"deepseek-chat"},
            .keys = {{.service = "deepseek-primary"}}
        });
    return options;
}

[[nodiscard]] auto rejected_with(const std::expected<void, std::string>& result, std::string_view fragment)
    -> bool
{
    return !result && result.error().contains(fragment);
}

class scripted_model final : public framework_ai::chat_model
{
public:
    std::optional<std::string> failure;
    std::vector<std::string> reasoning_deltas;
    std::vector<std::string> deltas{"first segment", "second segment"};
    std::vector<framework_ai::chat_request> requests;
    std::size_t delivered{};

    auto invoke(framework_ai::chat_request request, const framework_ai::run_config&)
        -> cnetmod::task<std::expected<framework_ai::chat_response, std::string>> override
    {
        requests.push_back(std::move(request));
        if (failure)
            co_return std::unexpected{*failure};
        co_return response(join(deltas, deltas.size()), join(reasoning_deltas, reasoning_deltas.size()));
    }

    auto stream(framework_ai::chat_request request, stream_handler handler, const framework_ai::run_config&)
        -> cnetmod::task<std::expected<framework_ai::chat_response, std::string>> override
    {
        requests.push_back(std::move(request));
        if (failure)
            co_return std::unexpected{*failure};
        delivered = 0;
        std::size_t reasoning_delivered = 0;
        for (const auto& delta : reasoning_deltas)
        {
            framework_ai::chat_chunk chunk;
            chunk.delta_reasoning_content = delta;
            ++reasoning_delivered;
            if (!co_await handler(chunk))
                co_return response({}, join(reasoning_deltas, reasoning_delivered));
        }
        for (const auto& delta : deltas)
        {
            framework_ai::chat_chunk chunk;
            chunk.delta_content = delta;
            ++delivered;
            if (!co_await handler(chunk))
                break;
        }
        co_return response(join(deltas, delivered), join(reasoning_deltas, reasoning_delivered));
    }

private:
    [[nodiscard]] static auto join(const std::vector<std::string>& items, std::size_t count) -> std::string
    {
        std::string text;
        for (std::size_t index = 0; index < count && index < items.size(); ++index)
            text += items[index];
        return text;
    }

    [[nodiscard]] static auto response(std::string content, std::string reasoning = {})
        -> framework_ai::chat_response
    {
        framework_ai::chat_response result;
        cnetmod::openai::choice first;
        first.msg.content = std::move(content);
        first.msg.reasoning_content = std::move(reasoning);
        result.choices.push_back(std::move(first));
        result.token_usage.prompt_tokens = 11;
        result.token_usage.completion_tokens = 7;
        return result;
    }
};

[[nodiscard]] auto request_for(std::string provider, std::string model) -> app_ai::llm_request
{
    return app_ai::llm_request{
        .messages = {{.role = "system", .content = "rules"}, {.role = "user", .content = "question"}},
        .provider = std::move(provider),
        .model = std::move(model),
        .reasoning_effort = "low",
    };
}

void check_options_validation(checklist& expect)
{
    expect.check(config::validate_llm_options(options_fixture()).has_value(), "fixture options are valid");
    expect.check(
        config::validate_llm_options(config::llm_options{}).has_value(),
        "empty section disables LLM without error");

    auto defaults_without_providers = config::llm_options{};
    defaults_without_providers.default_provider = "openai";
    expect.check(
        rejected_with(config::validate_llm_options(defaults_without_providers), "providers is empty"),
        "defaults without providers are rejected");

    auto missing_default = options_fixture();
    missing_default.default_model.clear();
    expect.check(
        rejected_with(config::validate_llm_options(missing_default), "default_model"),
        "missing default_model is rejected");

    auto unreachable_provider = options_fixture();
    unreachable_provider.default_provider = "claude";
    expect.check(
        rejected_with(config::validate_llm_options(unreachable_provider), "default_provider=claude"),
        "unknown default_provider is rejected");

    auto unreachable_model = options_fixture();
    unreachable_model.default_model = "deepseek-chat";
    expect.check(
        rejected_with(config::validate_llm_options(unreachable_model), "default_model=deepseek-chat"),
        "default_model outside the default provider is rejected");

    auto duplicate_provider = options_fixture();
    duplicate_provider.providers[1].name = "openai";
    duplicate_provider.providers[1].keys = {{.service = "other"}};
    expect.check(
        rejected_with(config::validate_llm_options(duplicate_provider), "duplicate"),
        "duplicate provider names are rejected");

    auto duplicate_model = options_fixture();
    duplicate_model.providers[0].models.push_back("gpt-4o");
    expect.check(
        rejected_with(config::validate_llm_options(duplicate_model), "duplicate"),
        "duplicate models are rejected");

    auto duplicate_alias = options_fixture();
    duplicate_alias.providers[0].keys[1].name = "primary";
    expect.check(
        rejected_with(config::validate_llm_options(duplicate_alias), "duplicate"),
        "duplicate key aliases are rejected");

    auto shared_instance = options_fixture();
    shared_instance.providers[1].keys[0].service = "openai-primary";
    expect.check(
        rejected_with(config::validate_llm_options(shared_instance), "services.openai-primary"),
        "a services instance referenced twice is rejected");

    auto no_keys = options_fixture();
    no_keys.providers[1].keys.clear();
    expect.check(
        rejected_with(config::validate_llm_options(no_keys), "keys"),
        "providers without keys are rejected");

    auto custom_types = options_fixture();
    custom_types.providers[1].type = "deepseek";
    expect.check(
        config::validate_llm_options(custom_types).has_value(),
        "deepseek provider type is accepted");
    custom_types.providers[1].type = "gemini";
    expect.check(
        config::validate_llm_options(custom_types).has_value(),
        "gemini provider type is accepted");
    custom_types.providers[1].type = "claude";
    expect.check(
        config::validate_llm_options(custom_types).has_value(),
        "claude provider type is accepted");
    custom_types.providers[1].type = "qwen";
    expect.check(
        config::validate_llm_options(custom_types).has_value(),
        "extensible custom provider type identifier is accepted");

    auto wrong_type = options_fixture();
    wrong_type.providers[1].type = "invalid type!";
    expect.check(
        rejected_with(config::validate_llm_options(wrong_type), "identifier"),
        "malformed provider type is rejected");

    auto zero_attempts = options_fixture();
    zero_attempts.resilience.attempts_per_key = 0;
    expect.check(
        rejected_with(config::validate_llm_options(zero_attempts), "attempts_per_key"),
        "zero attempts per key is rejected");

    auto inverted_backoff = options_fixture();
    inverted_backoff.resilience.max_backoff_ms = 10;
    expect.check(
        rejected_with(config::validate_llm_options(inverted_backoff), "backoff"),
        "backoff ceiling below the initial backoff is rejected");
}

void check_directory_resolution(checklist& expect)
{
    const auto services = services_fixture();
    auto resolved = config::resolve_llm_directory(options_fixture(), services);
    expect.check(resolved.has_value(), "fixture resolves");
    if (!resolved)
        return;
    const auto* openai = resolved->find_provider("openai");
    const auto* deepseek = resolved->find_provider("deepseek");
    expect.check(
        openai != nullptr && openai->keys.size() == 2 && openai->keys[0].instance == "alpha" &&
            openai->keys[1].instance == "beta",
        "keys resolve to cnetmod instance names in declaration order");
    expect.check(
        openai != nullptr && openai->enabled_instances() == std::vector<std::string>{"alpha", "beta"},
        "enabled instances feed add_chat_model explicitly");
    expect.check(
        deepseek != nullptr && !deepseek->usable() && deepseek->keys[0].name == "deepseek-primary",
        "disabled instance keeps the provider listed but unusable; alias defaults to service");
    expect.check(resolved->usable(), "directory with one usable provider is usable");

    auto missing = services;
    missing.erase("openai-secondary");
    auto unknown = config::resolve_llm_directory(options_fixture(), missing);
    expect.check(
        !unknown && unknown.error().contains("llm.providers[0].keys[1]") &&
            unknown.error().contains("services.openai-secondary"),
        "unknown service reference is rejected with its path");

    auto wrong_type = services;
    wrong_type.at("openai-primary").name = "redis";
    auto rejected_type = config::resolve_llm_directory(options_fixture(), wrong_type);
    expect.check(
        !rejected_type && rejected_type.error().contains("type must be openai"),
        "non-openai service reference is rejected");

    auto empty_key = services;
    empty_key.at("openai-primary") = openai_service("alpha", "   ");
    auto rejected_key = config::resolve_llm_directory(options_fixture(), empty_key);
    expect.check(
        !rejected_key && rejected_key.error().contains("api_key must not be empty"),
        "blank api_key is rejected at load time");

    auto disabled_without_key = services;
    disabled_without_key.at("deepseek-primary") = openai_service("deepseek", "", false);
    auto tolerated = config::resolve_llm_directory(options_fixture(), disabled_without_key);
    expect.check(
        tolerated.has_value() && !tolerated->find_provider("deepseek")->usable(),
        "a disabled instance may leave its api_key empty");

    auto oversized_pool = services;
    oversized_pool.at("openai-primary").properties["pool_size"] = std::int64_t{4096};
    auto rejected_pool = config::resolve_llm_directory(options_fixture(), oversized_pool);
    expect.check(
        !rejected_pool && rejected_pool.error().contains("pool_size"),
        "pool_size above the cnetmod limit is rejected");
}

void check_target_resolution(checklist& expect)
{
    const auto directory = config::resolve_llm_directory(options_fixture(), services_fixture());
    if (!directory)
    {
        expect.check(false, "target fixture resolves");
        return;
    }
    const auto defaults = config::resolve_llm_target(*directory, "", "");
    expect.check(
        defaults && *defaults == config::llm_target{.provider = "openai", .model = "gpt-4o-mini"},
        "empty request falls back to the configured defaults");

    const auto explicit_model = config::resolve_llm_target(*directory, "", "gpt-4o");
    expect.check(
        explicit_model && explicit_model->model == "gpt-4o",
        "explicit model on the default provider is honored");

    const auto unknown_provider = config::resolve_llm_target(*directory, "claude", "");
    expect.check(
        !unknown_provider && unknown_provider.error() == config::llm_rejected_code,
        "unknown provider is ALGORITHM.FAILED");

    const auto unknown_model = config::resolve_llm_target(*directory, "openai", "gpt-5-unknown");
    expect.check(
        !unknown_model && unknown_model.error() == config::llm_rejected_code,
        "unknown model is ALGORITHM.FAILED");

    const auto disabled = config::resolve_llm_target(*directory, "deepseek", "deepseek-chat");
    expect.check(
        !disabled && disabled.error() == config::llm_unconfigured_code,
        "provider without enabled keys is DEPENDENCY.UNAVAILABLE");

    const auto empty = config::resolve_llm_target(config::llm_directory{}, "", "");
    expect.check(
        !empty && empty.error() == config::llm_unconfigured_code,
        "empty directory is DEPENDENCY.UNAVAILABLE");

    expect.check(
        config::llm_model_component("openai") == "llm:openai",
        "provider component naming is stable");
}

void check_composed_service(checklist& expect)
{
    auto directory = config::resolve_llm_directory(options_fixture(), services_fixture());
    if (!directory)
    {
        expect.check(false, "service fixture resolves");
        return;
    }
    auto openai = std::make_shared<scripted_model>();
    app_ai::composed_llm_service service{*directory, {{"openai", openai}}};
    expect.check(service.configured(), "service with a composed model is configured");

    auto completed = cnetmod::sync_wait(service.complete(request_for("", "")));
    expect.check(
        completed && completed->content == "first segmentsecond segment" && completed->tokens_in == 11 &&
            completed->tokens_out == 7,
        "completion content and usage are translated back");
    expect.check(
        openai->requests.size() == 1 && openai->requests[0].model == "gpt-4o-mini" &&
            openai->requests[0].messages.size() == 2 && openai->requests[0].messages[0].role == "system",
        "request is translated with the resolved model and message roles");
    expect.check(
        !openai->requests.empty() && openai->requests[0].to_json().contains("\"reasoning_effort\":\"low\""),
        "openai dialect translates reasoning_effort when requested");

    auto unknown = cnetmod::sync_wait(service.complete(request_for("claude", "")));
    expect.check(
        !unknown && unknown.error() == error_code::ai_request_failed && openai->requests.size() == 1,
        "unknown provider is rejected before any upstream call");

    auto unconfigured = cnetmod::sync_wait(service.complete(request_for("deepseek", "deepseek-chat")));
    expect.check(
        !unconfigured && unconfigured.error() == error_code::upstream_unavailable,
        "provider without a composed model is DEPENDENCY.UNAVAILABLE");

    openai->failure = "all keys exhausted";
    auto failed = cnetmod::sync_wait(service.complete(request_for("", "")));
    expect.check(
        !failed && failed.error() == error_code::ai_request_failed,
        "upstream failure after the composed fallbacks is ALGORITHM.FAILED");
    openai->failure.reset();

    std::vector<std::string> received;
    const app_ai::llm_delta_sink collect = [&received](std::string_view delta) -> cnetmod::task<bool> {
        received.emplace_back(delta);
        co_return true;
    };
    auto streamed = cnetmod::sync_wait(service.stream(request_for("", ""), collect));
    expect.check(
        streamed && streamed->content == "first segmentsecond segment" &&
            received == std::vector<std::string>{"first segment", "second segment"},
        "stream forwards every delta in order");

    std::vector<std::string> partial;
    const app_ai::llm_delta_sink disconnect = [&partial](std::string_view delta) -> cnetmod::task<bool> {
        partial.emplace_back(delta);
        co_return false;
    };
    auto truncated = cnetmod::sync_wait(service.stream(request_for("", ""), disconnect));
    expect.check(
        truncated && truncated->content == "first segment" && partial.size() == 1 && openai->delivered == 1,
        "client disconnect stops the upstream stream and returns the partial text");

    app_ai::composed_llm_service empty{config::llm_directory{}, {}};
    expect.check(!empty.configured(), "empty directory is not configured");
}

void check_catalog(checklist& expect)
{
    const auto directory = config::resolve_llm_directory(options_fixture(), services_fixture());
    if (!directory)
    {
        expect.check(false, "catalog fixture resolves");
        return;
    }
    const auto snapshot = app_ai::llm_catalog(*directory);
    expect.check(
        snapshot.configured && snapshot.default_provider == "openai" && snapshot.providers.size() == 2 &&
            snapshot.providers[0].is_default && !snapshot.providers[1].keys[0].configured,
        "catalog snapshot reflects defaults and key availability");

    const auto document = app_ai::llm_catalog_document(*directory);
    const auto json = cnetmod::json::write_document(document).value_or("");
    expect.check(
        json.contains("\"name\":\"openai\"") && json.contains("\"models\":[\"gpt-4o-mini\",\"gpt-4o\"]") &&
            json.contains("\"model_capabilities\""),
        "catalog json lists providers, models, and model capabilities");
    expect.check(
        !json.contains("sk-test") && !json.contains("api.example.test") && !json.contains("alpha") &&
            !json.contains("openai-primary"),
        "catalog json never exposes keys, endpoints, instances or service names");

    const auto empty =
        cnetmod::json::write_document(app_ai::llm_catalog_document(config::llm_directory{})).value_or("");
    expect.check(
        empty.contains("\"configured\":false") && empty.contains("\"providers\":[]"),
        "unconfigured catalog is an empty, non-error document");
}

void set_variable(const char* name, const char* value)
{
#if defined(_WIN32)
    (void)_putenv_s(name, value);
#else
    (void)setenv(name, value, 1);
#endif
}

[[nodiscard]] auto load_directory(const std::filesystem::path& path)
    -> std::expected<config::llm_directory, std::string>
{
    auto configuration = cnetmod::application::load_configuration(path);
    if (!configuration)
        return std::unexpected{configuration.error().describe()};
    cnetmod::application::options_registry registry;
    registry.section<config::llm_options>(std::string{config::llm_section_name}, true)
        .validate(config::validate_llm_options);
    if (auto bound = registry.bind(*configuration); !bound)
        return std::unexpected{bound.error().describe()};
    return config::resolve_llm_directory(
        *registry.current<config::llm_options>(config::llm_section_name),
        configuration->services);
}

void check_end_to_end_configuration(checklist& expect)
{
    const auto directory = std::filesystem::temp_directory_path();
    const auto path = directory / "cnetboot_llm_settings_test.yaml";
    set_variable("CNETBOOT_TEST_LLM_KEY", "sk-test-not-a-real-key");
    {
        std::ofstream stream{path, std::ios::binary | std::ios::trunc};
        stream << "application:\n"
                  "  name: cnetboot\n"
                  "llm:\n"
                  "  default_provider: openai\n"
                  "  default_model: gpt-4o-mini\n"
                  "  providers:\n"
                  "    - name: openai\n"
                  "      type: openai\n"
                  "      models: [gpt-4o-mini, gpt-4o]\n"
                  "      keys:\n"
                  "        - name: primary\n"
                  "          service: openai-primary\n"
                  "        - name: secondary\n"
                  "          service: openai-secondary\n"
                  "services:\n"
                  "  openai-primary:\n"
                  "    type: openai\n"
                  "    instance: alpha\n"
                  "    enabled: true\n"
                  "    base_url: https://api.example.test/v1\n"
                  "    api_key: ${CNETBOOT_TEST_LLM_KEY}\n"
                  "    pool_size: 4\n"
                  "  openai-secondary:\n"
                  "    type: openai\n"
                  "    instance: beta\n"
                  "    enabled: true\n"
                  "    base_url: https://api2.example.test/v1\n"
                  "    api_key: ${CNETBOOT_TEST_LLM_KEY}\n"
                  "    pool_size: 2\n";
    }
    auto loaded = load_directory(path);
    expect.check(
        loaded.has_value(),
        loaded ? std::string{"yaml llm section decodes and resolves"}
               : std::format("yaml llm section decodes and resolves: {}", loaded.error()));
    if (loaded)
    {
        const auto* openai = loaded->find_provider("openai");
        expect.check(
            openai != nullptr && openai->keys.size() == 2 && openai->keys[0].instance == "alpha" &&
                openai->keys[1].instance == "beta" && loaded->usable() &&
                loaded->resilience.attempts_per_key == 1,
            "yaml keys resolve to instances and resilience takes its defaults");
    }

    const auto other = directory / "cnetboot_llm_settings_missing_env.yaml";
    {
        std::ofstream stream{other, std::ios::binary | std::ios::trunc};
        stream << "application:\n"
                  "  name: cnetboot\n"
                  "llm:\n"
                  "  default_provider: openai\n"
                  "  default_model: gpt-4o-mini\n"
                  "  providers:\n"
                  "    - name: openai\n"
                  "      models: [gpt-4o-mini]\n"
                  "      keys:\n"
                  "        - service: openai-primary\n"
                  "services:\n"
                  "  openai-primary:\n"
                  "    type: openai\n"
                  "    instance: alpha\n"
                  "    enabled: true\n"
                  "    base_url: https://api.example.test/v1\n"
                  "    api_key: ${CNETBOOT_TEST_LLM_KEY_ABSENT:-}\n";
    }
    expect.check(
        !load_directory(other).has_value(),
        "an absent api_key environment variable fails at load time");

    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::remove(other, ignored);
}

} // namespace

void check_provider_dialects_and_generator_streaming(checklist& expect)
{
    // OpenAI modern reasoning (GPT-5.6 / o3-mini) vs standard GPT-4o-mini.
    {
        auto req = request_for("openai", "gpt-5.6");
        req.temperature = 0.2;
        req.max_tokens = 2048;
        req.reasoning_effort = "high";
        req.service_tier = "fast";
        const auto wire = app_ai::adapt_chat_request("openai", "gpt-5.6", req);
        const auto json = wire.to_json();
        expect.check(
            wire.max_completion_tokens == 2048 && wire.temperature == 1.0 &&
                json.contains("\"max_completion_tokens\":2048") &&
                json.contains("\"reasoning_effort\":\"high\"") &&
                json.contains("\"service_tier\":\"priority\""),
            "openai gpt-5.6 maps reasoning_effort and fast mode to service_tier=priority");
    }

    // DeepSeek 4.1 thinking toggle vs DeepSeek reasoner.
    {
        auto toggle_req = request_for("deepseek", "deepseek-4.1");
        toggle_req.thinking_enabled = true;
        const auto toggle_json =
            app_ai::adapt_chat_request("deepseek", "deepseek-4.1", toggle_req).to_json();
        expect.check(
            toggle_json.contains("\"thinking\":{\"type\":\"enabled\"}") &&
                !toggle_json.contains("reasoning_effort"),
            "deepseek-4.1 maps thinking toggle without leaking reasoning_effort");

        auto reasoner_req = request_for("deepseek", "deepseek-reasoner");
        reasoner_req.reasoning_effort = "high";
        const auto reasoner_wire = app_ai::adapt_chat_request(
            "deepseek",
            "deepseek-reasoner",
            reasoner_req);
        expect.check(
            reasoner_wire.temperature == 1.0 && !reasoner_wire.to_json().contains("reasoning_effort"),
            "deepseek-reasoner sets temperature=1.0 and omits reasoning_effort");
    }

    // Gemini 4 thinking_budget and reasoning_effort.
    {
        auto budget_req = request_for("gemini", "gemini-4-flash");
        budget_req.thinking_budget = 2048;
        const auto budget_json =
            app_ai::adapt_chat_request("gemini", "gemini-4-flash", budget_req).to_json();
        expect.check(
            budget_json.contains("\"thinking_budget\":2048") &&
                budget_json.contains("\"include_thoughts\":true"),
            "gemini-4-flash translates thinking_budget into google.thinking_config");

        auto effort_req = request_for("google", "gemini-4-pro");
        effort_req.reasoning_effort = "medium";
        const auto effort_json = app_ai::adapt_chat_request("google", "gemini-4-pro", effort_req).to_json();
        expect.check(
            effort_json.contains("\"reasoning_effort\":\"medium\""),
            "google alias resolves to gemini dialect with reasoning_effort");
    }

    // Claude extended thinking enforces temperature=1.0 and max_tokens > budget_tokens.
    {
        auto claude_req = request_for("claude", "claude-sonnet-4-5");
        claude_req.temperature = 0.3;
        claude_req.max_tokens = 1024;
        claude_req.reasoning_effort = "medium";
        claude_req.service_tier = "fast";
        const auto wire = app_ai::adapt_chat_request("anthropic", "claude-sonnet-4-5", claude_req);
        const auto json = wire.to_json();
        expect.check(
            wire.temperature == 1.0 && wire.max_tokens >= 5120 && json.contains("\"budget_tokens\":4096") &&
                json.contains("\"type\":\"enabled\"") && json.contains("\"speed\":\"fast\""),
            "claude dialect maps thinking budget, fast mode, and enforces invariants");
    }

    // Concurrent registrations must publish both the canonical entry and its aliases.
    {
        std::barrier start{4};
        std::atomic_int failures{};
        {
            std::vector<std::jthread> workers;
            for (int i = 0; i < 4; ++i)
                workers.emplace_back([&, i] {
                    start.arrive_and_wait();
                    for (int j = 0; j < 16; ++j)
                    {
                        const auto name = std::format("test-{}-{}", i, j);
                        const auto alias = name + "-alias";
                        app_ai::register_provider_dialect(
                            {.name = name,
                                .aliases = {alias},
                                .describe = [name](std::string_view, std::string_view) {
                                    return app_ai::llm_model_capabilities{.provider_type = name};
                                }});
                        if (app_ai::describe_model_capabilities(alias, "test").provider_type != name)
                            ++failures;
                    }
                });
        }
        const auto all = app_ai::registered_provider_dialects();
        expect.check(
            failures == 0 &&
                std::ranges::count_if(all, [](const auto& name) { return name.starts_with("test-"); }) ==
                    64,
            "concurrent dialect registration preserves aliases and every writer");
    }

    // Extensible custom dialect registration without framework hardcoding.
    {
        app_ai::register_provider_dialect(
            app_ai::llm_provider_dialect{
                .name = "qwen",
                .aliases = {"dashscope"},
                .describe =
                    [](std::string_view provider_type, std::string_view model) {
                        app_ai::llm_model_capabilities caps;
                        caps.model = std::string{model};
                        caps.provider_type = std::string{provider_type};
                        caps.protocol = app_ai::thinking_protocol::passthrough;
                        caps.supports_thinking = true;
                        return caps;
                    },
                .adapt =
                    [](const app_ai::llm_model_capabilities&,
                        const app_ai::llm_request& req,
                        framework_ai::chat_request& wire) {
                        if (req.thinking_enabled.has_value())
                            wire.extra_body["enable_thinking"] = *req.thinking_enabled;
                    },
            });
        auto qwen_req = request_for("qwen", "qwen3-max");
        qwen_req.thinking_enabled = true;
        const auto wire = app_ai::adapt_chat_request("dashscope", "qwen3-max", qwen_req);
        expect.check(
            wire.to_json().contains("\"enable_thinking\":true"),
            "custom registered dialect and alias adapt wire requests");
    }

    // Pull-based async_generator streaming separates reasoning_delta and content_delta.
    {
        auto directory = config::resolve_llm_directory(options_fixture(), services_fixture());
        if (!directory)
        {
            expect.check(false, "generator fixture resolves");
            return;
        }
        auto model = std::make_shared<scripted_model>();
        model->reasoning_deltas = {"step 1. ", "step 2."};
        model->deltas = {"final ", "answer"};
        app_ai::composed_llm_service service{*directory, {{"openai", model}}};

        auto collect_all = [&]() -> cnetmod::task<bool> {
            std::vector<std::string> reasoning;
            std::vector<std::string> content;
            std::optional<app_ai::llm_completion> done;
            auto events = service.stream_events(request_for("", ""));
            while (auto event = co_await events.next())
            {
                if (const auto* r = std::get_if<app_ai::reasoning_delta>(&*event))
                    reasoning.push_back(r->text);
                else if (const auto* c = std::get_if<app_ai::content_delta>(&*event))
                    content.push_back(c->text);
                else if (const auto* comp = std::get_if<app_ai::llm_completion>(&*event))
                    done = *comp;
            }
            co_return reasoning == std::vector<std::string>{"step 1. ", "step 2."} &&
                content == std::vector<std::string>{"final ", "answer"} && done.has_value() &&
                done->reasoning_content == "step 1. step 2." && done->content == "final answer" &&
                done->tokens_in == 11 && done->tokens_out == 7;
        };
        expect.check(
            cnetmod::sync_wait(collect_all()),
            "async_generator stream_events yields reasoning, content, and completion in order");

        auto stop_early = [&]() -> cnetmod::task<bool> {
            std::size_t count = 0;
            auto events = service.stream_events(request_for("", ""));
            while (auto event = co_await events.next())
            {
                ++count;
                if (count == 1)
                    break;
            }
            co_return count == 1;
        };
        expect.check(
            cnetmod::sync_wait(stop_early()) && model->delivered == 0,
            "breaking out of async_generator cancels upstream stream cleanly");
    }
}

auto main() -> int
{
    checklist expect;
    check_options_validation(expect);
    check_directory_resolution(expect);
    check_target_resolution(expect);
    check_composed_service(expect);
    check_catalog(expect);
    check_provider_dialects_and_generator_streaming(expect);
    check_end_to_end_configuration(expect);
    return expect.report();
}
