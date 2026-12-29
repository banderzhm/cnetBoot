module cnetboot.framework.web.rate_limit;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware.rate_limiter;
import cnetboot.framework.error;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;

namespace cnetboot::framework::web {
namespace {

    [[nodiscard]] auto validate_rule(const rate_limit_rule& rule, std::string_view name)
        -> std::expected<void, std::string>
    {
        if (!(rule.rate_per_second > 0.0) || !(rule.burst >= 1.0))
            return std::unexpected{std::format(
                "rate_limits.{} requires rate_per_second > 0 and burst >= 1", name)};
        return {};
    }

    [[nodiscard]] auto make_limiter(const rate_limit_rule& rule,
        const std::vector<std::string>& trusted_proxies) -> cnetmod::http::middleware_fn
    {
        return cnetmod::rate_limiter({
            .rate = rule.rate_per_second,
            .burst = rule.burst,
            .trusted_proxies = trusted_proxies,
            .on_limited = [](cnetmod::http::request_context& request, std::chrono::seconds)
            {
                respond_error(request,
                    cnetboot::framework::error::error_code::request_rate_limited);
            },
        });
    }


    struct policy_limiters
    {
        cnetmod::http::middleware_fn login;
        cnetmod::http::middleware_fn ai;

        [[nodiscard]] auto select(rate_limit_policy policy) const
            -> const cnetmod::http::middleware_fn&
        {
            switch (policy)
            {
            case rate_limit_policy::login:
                return login;
            case rate_limit_policy::ai:
                return ai;
            }
            throw std::logic_error{"unknown rate limit policy"};
        }
    };

    auto dispatch_rate_limit(
        std::shared_ptr<const policy_limiters> limiters,
        cnetmod::http::request_context& request,
        cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        const auto* endpoint = request.endpoint();
        const auto* declared = endpoint == nullptr
            ? nullptr
            : endpoint->metadata.find<rate_limited>();
        if (declared == nullptr)
        {
            co_await next();
            co_return;
        }
        co_await limiters->select(declared->policy)(request, std::move(next));
    }

    auto dispatch_distributed_rate_limit(
        std::shared_ptr<const edge_options> opts,
        std::shared_ptr<distributed_rate_limit_store> store,
        cnetmod::http::middleware_fn fallback,
        cnetmod::http::request_context& request,
        cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        const auto* endpoint = request.endpoint();
        const auto* declared = endpoint == nullptr
            ? nullptr
            : endpoint->metadata.find<rate_limited>();
        if (declared == nullptr)
        {
            co_await next();
            co_return;
        }
        if (!store)
        {
            co_await fallback(request, std::move(next));
            co_return;
        }

        const auto& rule = declared->policy == rate_limit_policy::login
            ? opts->rate_limits.login
            : opts->rate_limits.ai;
        const auto policy_name = declared->policy == rate_limit_policy::login
            ? std::string_view{"login"}
            : std::string_view{"ai"};
        const auto tenant = cnetboot::framework::tenant::current_tenant(request);
        const auto ip = client_ip(request, *opts);
        const auto key = std::format("cnetboot:rl:{}:{}:{}",
            tenant.empty() ? "default" : tenant,
            policy_name, ip);

        const auto decision = co_await store->allow(key, rule.rate_per_second, rule.burst);
        if (!decision)
        {
            // Automatic failover to local in-process limiter when Redis is unavailable.
            co_await fallback(request, std::move(next));
            co_return;
        }

        request.resp().set_header("X-RateLimit-Limit", std::to_string(decision->limit));
        request.resp().set_header("X-RateLimit-Remaining", std::to_string(decision->remaining));
        if (!decision->allowed)
        {
            request.resp().set_header("Retry-After",
                std::to_string(std::max<std::int64_t>(1, decision->retry_after_seconds)));
            respond_error(request,
                cnetboot::framework::error::error_code::request_rate_limited);
            co_return;
        }
        co_await next();
    }

} // namespace

auto validate_edge_options(const edge_options& options)
    -> std::expected<void, std::string>
{
    for (const auto& proxy : options.trusted_proxies)
        if (proxy.find_first_not_of(" \t") == std::string::npos)
            return std::unexpected{std::string{"trusted_proxies must not contain empty entries"}};
    if (auto valid = validate_rule(options.rate_limits.login, "login"); !valid)
        return valid;
    return validate_rule(options.rate_limits.ai, "ai");
}

auto with_rate_limit(cnetmod::http::endpoint_metadata metadata,
    rate_limit_policy policy) -> cnetmod::http::endpoint_metadata
{
    metadata.add(rate_limited{.policy = policy});
    return metadata;
}

auto client_ip(const cnetmod::http::request_context& request,
    const edge_options& options) -> std::string
{
    return cnetmod::http::resolve_client_ip(request, options.trusted_proxies);
}

auto rate_limit_middleware(const edge_options& options) -> cnetmod::http::middleware_fn
{
    auto limiters = std::make_shared<const policy_limiters>(policy_limiters{
        .login = make_limiter(options.rate_limits.login, options.trusted_proxies),
        .ai = make_limiter(options.rate_limits.ai, options.trusted_proxies),
    });
    return [limiters](cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        return dispatch_rate_limit(limiters, request, std::move(next));
    };
}

auto distributed_rate_limit_middleware(
    const edge_options& options,
    std::shared_ptr<distributed_rate_limit_store> store)
    -> cnetmod::http::middleware_fn
{
    auto fallback = rate_limit_middleware(options);
    auto opts = std::make_shared<const edge_options>(options);
    return [opts = std::move(opts),
               store = std::move(store),
               fallback = std::move(fallback)](
               cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        return dispatch_distributed_rate_limit(
            opts, store, fallback, request, std::move(next));
    };
}

auto with_named_rate_limit(cnetmod::http::endpoint_metadata metadata,
    std::string policy) -> cnetmod::http::endpoint_metadata
{
    metadata.add(named_rate_limited{.policy = std::move(policy)});
    return metadata;
}

auto validate_rate_limit_rule(const rate_limit_rule& rule, std::string_view name)
    -> std::expected<void, std::string>
{
    return validate_rule(rule, name);
}

auto named_rate_limit_middleware(
    std::vector<std::string> trusted_proxies,
    std::unordered_map<std::string, rate_limit_rule> rules,
    std::function<void(cnetmod::http::request_context&)> on_limited)
    -> cnetmod::http::middleware_fn
{
    auto limiters = std::make_shared<std::unordered_map<std::string, cnetmod::http::middleware_fn>>();
    limiters->reserve(rules.size());
    for (const auto& [name, rule] : rules)
    {
        auto handler = on_limited
            ? [cb = on_limited](cnetmod::http::request_context& req, std::chrono::seconds) { cb(req); }
            : std::function<void(cnetmod::http::request_context&, std::chrono::seconds)>{
                  [](cnetmod::http::request_context& req, std::chrono::seconds)
                  {
                      respond_error(req,
                          cnetboot::framework::error::error_code::request_rate_limited);
                  }};
        limiters->emplace(name, cnetmod::rate_limiter({
            .rate = rule.rate_per_second,
            .burst = rule.burst,
            .trusted_proxies = trusted_proxies,
            .on_limited = std::move(handler),
        }));
    }
    return [limiters = std::move(limiters)](
               cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        const auto* endpoint = request.endpoint();
        const auto* declared = endpoint == nullptr
            ? nullptr
            : endpoint->metadata.find<named_rate_limited>();
        if (declared == nullptr)
            return next();
        const auto it = limiters->find(declared->policy);
        if (it == limiters->end())
            return next();
        return it->second(request, std::move(next));
    };
}

} // namespace cnetboot::framework::web
