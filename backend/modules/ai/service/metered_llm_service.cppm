/**
 * @brief Transparent SaaS policy & Gas-metering decorator for llm_service.
 *        Wrapping the concrete LLM service in DI guarantees every AI/Chat
 *        caller automatically enforces tenant_capsule policy and gas_bank
 *        reservation/settlement without per-caller boilerplate.
 */
export module cnetboot.ai.service.metered_llm_service;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_saas_guard;
import cnetboot.ai.service.llm_service;
import cnetboot.framework.error;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::ai {

struct metered_llm_options
{
    std::string default_tenant{"default"};
    std::int64_t default_estimated_gas{500};
    cnetboot::framework::saas::gas_pricing pricing{};
    bool strict_tenant_capsule{true};
};

class metered_llm_service final : public llm_service
{
public:
    metered_llm_service(
        std::shared_ptr<llm_service> inner,
        std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules,
        std::shared_ptr<cnetboot::framework::saas::gas_bank> bank,
        metered_llm_options options = {}) noexcept
        : inner_{std::move(inner)},
          capsules_{std::move(capsules)},
          bank_{std::move(bank)},
          options_{std::move(options)}
    {}

    [[nodiscard]] auto configured() const noexcept -> bool override
    {
        return inner_ && inner_->configured();
    }

    [[nodiscard]] auto complete(const llm_request& request)
        -> cnetmod::task<std::expected<llm_completion, cnetboot::framework::error::error_code>> override
    {
        using error_code = cnetboot::framework::error::error_code;
        namespace saas = cnetboot::framework::saas;

        if (!inner_)
            co_return std::unexpected{error_code::upstream_unavailable};

        auto scope = resolve_scope(request.tenant_id);
        if (!scope)
            co_return std::unexpected{scope.error()};

        llm_request guarded = request;
        if (auto allowed = enforce_tenant_ai_policy(*scope, guarded); !allowed)
            co_return std::unexpected{allowed.error()};

        if (!bank_)
            co_return co_await inner_->complete(guarded);

        const bool fast_mode = guarded.service_tier == "fast" || guarded.service_tier == "priority";
        const auto est = estimate_gas(guarded, fast_mode);
        auto reservation = co_await bank_->reserve(
            *scope,
            est,
            guarded.model.empty() ? std::string{"default"} : guarded.model);
        if (!reservation)
            co_return std::unexpected{error_code::request_rate_limited};

        saas::gas_lease lease{bank_.get(), std::move(*reservation)};
        auto result = co_await inner_->complete(guarded);
        if (!result)
        {
            co_await lease.settle(0);
            co_return std::unexpected{result.error()};
        }

        const int reasoning_tokens = static_cast<int>((result->reasoning_content.size() + 3) / 4);
        const auto exact =
            options_.pricing.exact_cost(result->tokens_in, result->tokens_out, reasoning_tokens, fast_mode);
        co_await lease.settle(std::max<std::int64_t>(1, exact));
        co_return result;
    }

    [[nodiscard]] auto stream_events(llm_request request)
        -> cnetmod::async_generator<llm_stream_event> override
    {
        using error_code = cnetboot::framework::error::error_code;

        if (!inner_)
        {
            co_yield stream_error{error_code::upstream_unavailable};
            co_return;
        }

        auto scope = resolve_scope(request.tenant_id);
        if (!scope)
        {
            co_yield stream_error{scope.error()};
            co_return;
        }

        if (!bank_)
        {
            if (auto allowed = enforce_tenant_ai_policy(*scope, request); !allowed)
            {
                co_yield stream_error{allowed.error()};
                co_return;
            }
            auto events = inner_->stream_events(std::move(request));
            while (auto ev = co_await events.next())
                co_yield std::move(*ev);
            co_return;
        }

        const bool fast_mode = request.service_tier == "fast" || request.service_tier == "priority";
        const auto est = estimate_gas(request, fast_mode);
        auto events = stream_with_gas(*inner_, *scope, *bank_, options_.pricing, std::move(request), est);
        while (auto ev = co_await events.next())
            co_yield std::move(*ev);
    }

private:
    [[nodiscard]] auto resolve_scope(std::string_view req_tenant) const
        -> std::expected<cnetboot::framework::saas::tenant_scope, cnetboot::framework::error::error_code>
    {
        using error_code = cnetboot::framework::error::error_code;
        namespace saas = cnetboot::framework::saas;

        const std::string_view tid = !req_tenant.empty() ? req_tenant
                                                         : std::string_view{options_.default_tenant};
        if (capsules_)
        {
            if (auto issued = saas::tenant_scope_issuer::issue_from_store(*capsules_, tid))
                return *issued;
        }
        if (options_.strict_tenant_capsule)
            return std::unexpected{error_code::auth_forbidden};

        auto fallback = std::make_shared<saas::tenant_capsule>(
            saas::tenant_capsule{.tenant_id = std::string{tid}, .plan = "free"});
        return *saas::tenant_scope_issuer::issue(std::move(fallback));
    }

    [[nodiscard]] auto estimate_gas(const llm_request& req, bool fast_mode) const noexcept -> std::int64_t
    {
        const auto est = options_.pricing.exact_cost(
            256,
            std::max(req.max_tokens, 256),
            req.thinking_budget.value_or(0),
            fast_mode);
        return std::max<std::int64_t>(options_.default_estimated_gas, est);
    }

    std::shared_ptr<llm_service> inner_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    std::shared_ptr<cnetboot::framework::saas::gas_bank> bank_;
    metered_llm_options options_;
};

} // namespace cnetboot::ai
