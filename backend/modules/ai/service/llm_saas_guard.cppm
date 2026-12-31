export module cnetboot.ai.service.llm_saas_guard;

import std;
import cnetmod.coro.generator;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_service;

export namespace cnetboot::ai {

[[nodiscard]] auto enforce_tenant_ai_policy(
    const cnetboot::framework::saas::tenant_scope& scope,
    llm_request& request) -> std::expected<void, cnetboot::framework::error::error_code>;

[[nodiscard]] auto stream_with_gas(
    llm_service& llm,
    const cnetboot::framework::saas::tenant_scope& scope,
    cnetboot::framework::saas::gas_bank& bank,
    const cnetboot::framework::saas::gas_pricing& pricing,
    llm_request request,
    std::int64_t estimated_gas) -> cnetmod::async_generator<llm_stream_event>;

} // namespace cnetboot::ai

namespace cnetboot::ai {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;

[[nodiscard]] auto is_fast_tier(std::string_view tier) noexcept -> bool
{
    return tier == "fast" || tier == "priority";
}

} // namespace

auto enforce_tenant_ai_policy(const saas::tenant_scope& scope, llm_request& request)
    -> std::expected<void, error_code>
{
    const auto& caps = scope.capsule();
    if (!request.model.empty() && !caps.allows_model(request.model))
        return std::unexpected{error_code::auth_forbidden};

    if (!caps.allow_fast_mode && is_fast_tier(request.service_tier))
        return std::unexpected{error_code::auth_forbidden};

    if (!caps.allow_thinking)
    {
        request.thinking_enabled = false;
        request.thinking_budget.reset();
        request.reasoning_effort.clear();
    }
    else if (request.thinking_budget)
    {
        request.thinking_budget = caps.clamp_thinking_budget(*request.thinking_budget);
    }

    if (!caps.byok_provider.empty())
        request.provider = caps.byok_provider;

    return {};
}

auto stream_with_gas(
    llm_service& llm,
    const saas::tenant_scope& scope,
    saas::gas_bank& bank,
    const saas::gas_pricing& pricing,
    llm_request request,
    std::int64_t estimated_gas) -> cnetmod::async_generator<llm_stream_event>
{
    if (auto allowed = enforce_tenant_ai_policy(scope, request); !allowed)
    {
        co_yield stream_error{allowed.error()};
        co_return;
    }

    const bool fast_mode = is_fast_tier(request.service_tier);
    auto reservation = co_await bank.reserve(
        scope,
        estimated_gas,
        request.model.empty() ? std::string{"default"} : request.model);
    if (!reservation)
    {
        co_yield stream_error{error_code::request_rate_limited};
        co_return;
    }

    saas::gas_lease lease{&bank, std::move(*reservation)};
    auto events = llm.stream_events(std::move(request));

    while (auto event = co_await events.next())
    {
        if (auto* r = std::get_if<reasoning_delta>(&*event))
        {
            const auto cost = pricing.chunk_estimate(r->text.size(), true, fast_mode);
            if (!lease.consume(cost))
            {
                co_await lease.settle(lease.consumed());
                co_yield stream_error{error_code::request_rate_limited};
                co_return;
            }
            co_yield std::move(*r);
        }
        else if (auto* c = std::get_if<content_delta>(&*event))
        {
            const auto cost = pricing.chunk_estimate(c->text.size(), false, fast_mode);
            if (!lease.consume(cost))
            {
                co_await lease.settle(lease.consumed());
                co_yield stream_error{error_code::request_rate_limited};
                co_return;
            }
            co_yield std::move(*c);
        }
        else if (auto* done = std::get_if<llm_completion>(&*event))
        {
            const int reasoning_tokens = static_cast<int>((done->reasoning_content.size() + 3) / 4);
            const auto exact =
                pricing.exact_cost(done->tokens_in, done->tokens_out, reasoning_tokens, fast_mode);
            co_await lease.settle(std::max(exact, lease.consumed()));
            co_yield std::move(*done);
            co_return;
        }
        else if (const auto* err = std::get_if<stream_error>(&*event))
        {
            co_await lease.settle(lease.consumed());
            co_yield *err;
            co_return;
        }
    }

    co_await lease.settle(lease.consumed());
}

} // namespace cnetboot::ai
