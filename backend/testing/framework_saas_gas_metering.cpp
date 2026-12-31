import std;
import cnetmod.ai;
import cnetmod.protocol.openai;
import cnetmod.application.configuration;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_saas_guard;
import cnetboot.ai.service.composed_llm_service;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace config = cnetboot::framework::config;
namespace saas = cnetboot::framework::saas;
namespace ai = cnetboot::ai;
namespace framework_ai = cnetmod::ai;

class checklist
{
public:
    void check(bool condition, std::string_view label)
    {
        ++total_;
        if (!condition)
            failures_.emplace_back(label);
    }

    [[nodiscard]] auto report() const -> int
    {
        for (const auto& name : failures_)
            std::println("  FAILED: {}", name);
        std::println("framework_saas_gas_metering: {} checks, {} failures", total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

class scripted_stream_model final : public framework_ai::chat_model
{
public:
    std::vector<std::string> reasoning_deltas;
    std::vector<std::string> content_deltas;
    std::size_t delivered_chunks{};

    auto invoke(framework_ai::chat_request, const framework_ai::run_config&)
        -> cnetmod::task<std::expected<framework_ai::chat_response, std::string>> override
    {
        co_return framework_ai::chat_response{};
    }

    auto stream(framework_ai::chat_request, stream_handler handler, const framework_ai::run_config&)
        -> cnetmod::task<std::expected<framework_ai::chat_response, std::string>> override
    {
        delivered_chunks = 0;
        std::string all_reasoning;
        std::string all_content;

        bool aborted = false;
        for (const auto& delta : reasoning_deltas)
        {
            framework_ai::chat_chunk chunk;
            chunk.delta_reasoning_content = delta;
            all_reasoning += delta;
            ++delivered_chunks;
            if (!co_await handler(chunk))
            {
                aborted = true;
                break;
            }
        }
        if (!aborted)
        {
            for (const auto& delta : content_deltas)
            {
                framework_ai::chat_chunk chunk;
                chunk.delta_content = delta;
                all_content += delta;
                ++delivered_chunks;
                if (!co_await handler(chunk))
                    break;
            }
        }

        framework_ai::chat_response resp;
        cnetmod::openai::choice choice;
        choice.msg.content = std::move(all_content);
        choice.msg.reasoning_content = std::move(all_reasoning);
        resp.choices.push_back(std::move(choice));
        resp.token_usage.prompt_tokens = 100;
        resp.token_usage.completion_tokens = 200;
        co_return resp;
    }
};

[[nodiscard]] auto make_directory() -> config::llm_directory
{
    config::llm_directory dir;
    dir.default_provider = "openai";
    dir.default_model = "gpt-5.6";
    dir.providers.push_back(
        config::llm_provider{
            .name = "openai",
            .type = "openai",
            .models = {"gpt-5.6", "gpt-5.5"},
            .keys = {
                {.name = "primary", .service = "openai-primary", .instance = "alpha", .enabled = true}
            },
        });
    dir.providers.push_back(
        config::llm_provider{
            .name = "tenant-byok",
            .type = "claude",
            .models = {"claude-sonnet-4-5"},
            .keys = {{.name = "byok", .service = "byok-primary", .instance = "byok", .enabled = true}},
        });
    return dir;
}

void check_tenant_capsule_and_policy(checklist& expect)
{
    saas::tenant_capsule_store store;
    store.put(
        saas::tenant_capsule{
            .tenant_id = "acme",
            .plan = "pro",
            .allowed_models = {"gpt-5.5"},
            .allow_thinking = true,
            .allow_fast_mode = false,
            .max_thinking_budget = 4096,
            .max_concurrent_streams = 2,
            .features = {"ai_chat"},
        });

    const auto scope = saas::tenant_scope_issuer::issue_from_store(store, "acme");
    expect.check(
        scope.has_value() && scope->tenant_id() == "acme" && !scope->is_system_admin() &&
            scope->scoped_key("session:1") == "tenant:acme:session:1",
        "tenant_scope is issued from capsule store with scoped keys");
    expect.check(
        !saas::tenant_scope_issuer::issue_from_store(store, "unknown").has_value(),
        "unknown tenant cannot obtain a tenant_scope");

    ai::llm_request disallowed_model{.model = "gpt-5.6"};
    expect.check(
        ai::enforce_tenant_ai_policy(*scope, disallowed_model) ==
            std::unexpected{error_code::auth_forbidden},
        "disallowed model is rejected by tenant capsule");

    ai::llm_request disallowed_fast{.model = "gpt-5.5", .service_tier = "fast"};
    expect.check(
        ai::enforce_tenant_ai_policy(*scope, disallowed_fast) ==
            std::unexpected{error_code::auth_forbidden},
        "fast mode is rejected when plan disables allow_fast_mode");

    ai::llm_request clamped{.model = "gpt-5.5", .thinking_budget = 16384};
    expect.check(
        ai::enforce_tenant_ai_policy(*scope, clamped).has_value() && clamped.thinking_budget == 4096,
        "thinking_budget is clamped to tenant capsule ceiling");

    const auto admin = saas::tenant_scope_issuer::issue_system_admin("ops-1");
    expect.check(
        admin.is_system_admin() && admin.capsule().gas_exempt,
        "system admin escape hatch is explicit and gas-exempt");
}

void check_concurrent_gas(checklist& expect)
{
    std::atomic_int entries{};
    saas::in_memory_gas_bank bank{[&](const saas::ledger_entry&) { ++entries; }};
    saas::tenant_capsule_store store;
    store.put(saas::tenant_capsule{.tenant_id = "shared", .max_concurrent_streams = 2});
    auto scope = *saas::tenant_scope_issuer::issue_from_store(store, "shared");
    std::barrier phase{8};
    std::atomic_int accepted{};
    {
        std::vector<std::jthread> workers;
        for (int i = 0; i < 8; ++i)
        {
            workers.emplace_back([&] {
                phase.arrive_and_wait();
                for (int j = 0; j < 100; ++j)
                    bank.credit("shared", 1);
                phase.arrive_and_wait();
                auto reserved = cnetmod::sync_wait(bank.reserve(scope, 10, "race"));
                if (reserved)
                    ++accepted;
                phase.arrive_and_wait();
                if (reserved)
                    bank.abandon(*reserved, 3);
            });
        }
    }
    expect.check(
        accepted == 2 && entries == 2 && bank.balance("shared") == 794 &&
            bank.active_streams("shared") == 0,
        "concurrent credit, reservation limit, refund and exactly one ledger entry per reservation");
}

void check_gas_cutoff_and_ledger(checklist& expect)
{
    std::vector<saas::ledger_entry> ledger;
    saas::in_memory_gas_bank bank{[&ledger](const saas::ledger_entry& entry) { ledger.push_back(entry); }};
    bank.credit("acme", 10);

    saas::tenant_capsule_store store;
    store.put(
        saas::tenant_capsule{
            .tenant_id = "acme",
            .plan = "starter",
            .allow_thinking = true,
            .allow_fast_mode = true,
            .max_concurrent_streams = 1,
        });
    const auto scope = *saas::tenant_scope_issuer::issue_from_store(store, "acme");

    auto model = std::make_shared<scripted_stream_model>();
    model->reasoning_deltas = {"think-1", "think-2", "think-3"};
    model->content_deltas = {"ans-1", "ans-2"};
    ai::composed_llm_service llm{make_directory(), {{"openai", model}}};
    const saas::gas_pricing pricing{};

    // Reserve only 2 gas units: stream must abort mid-flight after 2 chunks.
    auto run_cutoff = [&]() -> cnetmod::task<bool> {
        std::size_t deltas = 0;
        bool rate_limited = false;
        ai::llm_request req{
            .messages = {{.role = "user", .content = "solve"}},
            .model = "gpt-5.6",
        };
        auto events = ai::stream_with_gas(llm, scope, bank, pricing, req, 2);
        while (auto ev = co_await events.next())
        {
            if (std::holds_alternative<ai::reasoning_delta>(*ev) ||
                std::holds_alternative<ai::content_delta>(*ev))
                ++deltas;
            else if (const auto* err = std::get_if<ai::stream_error>(&*ev))
                rate_limited = (err->code == error_code::request_rate_limited);
        }
        co_return deltas == 2 && rate_limited;
    };

    expect.check(
        cnetmod::sync_wait(run_cutoff()),
        "mid-stream gas exhaustion stops generator immediately with rate_limited");
    expect.check(
        model->delivered_chunks == 3,
        "upstream stream is cancelled immediately on out-of-gas chunk");
    expect.check(
        bank.balance("acme") == 8 && bank.active_streams("acme") == 0,
        "balance deducts exact consumed gas and releases concurrency slot");
    expect.check(
        ledger.size() == 1 && ledger[0].amount == 2 && ledger[0].debit_account == "tenant:acme:balance" &&
            ledger[0].credit_account == "revenue:ai_usage",
        "double-entry ledger records exact settled usage");

    // Early client disconnect must settle consumed gas via RAII ~gas_lease().
    auto run_early_drop = [&]() -> cnetmod::task<void> {
        ai::llm_request req{
            .messages = {{.role = "user", .content = "hi"}},
            .model = "gpt-5.6",
        };
        auto events = ai::stream_with_gas(llm, scope, bank, pricing, req, 5);
        while (auto ev = co_await events.next())
        {
            (void)ev;
            break; // simulate client disconnect after 1st chunk
        }
        co_return;
    };
    cnetmod::sync_wait(run_early_drop());
    expect.check(
        bank.active_streams("acme") == 0 && bank.balance("acme") == 7 && ledger.size() == 2 &&
            ledger[1].amount == 1,
        "early client disconnect settles consumed gas via RAII and releases concurrency slot");

    // BYOK tenant bypasses platform balance deduction while routing to BYOK provider.
    store.put(
        saas::tenant_capsule{
            .tenant_id = "enterprise-byok",
            .plan = "enterprise",
            .gas_exempt = true,
            .byok_provider = "tenant-byok",
        });
    const auto byok_scope = *saas::tenant_scope_issuer::issue_from_store(store, "enterprise-byok");
    auto byok_model = std::make_shared<scripted_stream_model>();
    byok_model->content_deltas = {"ok"};
    ai::composed_llm_service byok_llm{make_directory(), {{"tenant-byok", byok_model}}};

    auto run_byok = [&]() -> cnetmod::task<bool> {
        bool completed = false;
        ai::llm_request req{
            .messages = {{.role = "user", .content = "hello"}},
            .model = "claude-sonnet-4-5",
        };
        auto events = ai::stream_with_gas(byok_llm, byok_scope, bank, pricing, req, 100);
        while (auto ev = co_await events.next())
            if (std::holds_alternative<ai::llm_completion>(*ev))
                completed = true;
        co_return completed;
    };
    expect.check(
        cnetmod::sync_wait(run_byok()) && bank.balance("enterprise-byok") == 0 &&
            bank.active_streams("enterprise-byok") == 0,
        "BYOK tenant routes to own provider without consuming platform gas");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_tenant_capsule_and_policy(expect);
    check_concurrent_gas(expect);
    check_gas_cutoff_and_ledger(expect);
    return expect.report();
}
