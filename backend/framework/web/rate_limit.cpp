module cnetboot.framework.web.rate_limit;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware.rate_limiter;
import cnetmod.protocol.redis;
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

redis_rate_limit_store::redis_rate_limit_store(
    cnetmod::redis::redis_template& redis) noexcept
    : redis_{&redis}
{
}

auto redis_rate_limit_store::allow(
    std::string_view key, double rate_per_second, double burst)
    -> cnetmod::task<std::expected<rate_limit_decision, std::string>>
{
    // Atomic Redis token-bucket script returning >= 0 (remaining tokens) when
    // allowed, or negative retry_after_ms when rejected.
    static constexpr std::string_view token_bucket_script =
        "local key=KEYS[1] "
        "local rate=tonumber(ARGV[1]) "
        "local burst=tonumber(ARGV[2]) "
        "local now_ms=tonumber(ARGV[3]) "
        "local data=redis.call('HMGET',key,'tokens','ts') "
        "local tokens=tonumber(data[1]) "
        "local ts=tonumber(data[2]) "
        "if not tokens or not ts then tokens=burst ts=now_ms else "
        "local delta=math.max(0,now_ms-ts)/1000.0 "
        "tokens=math.min(burst,tokens+delta*rate) ts=now_ms end "
        "local ttl=math.max(2,math.ceil((burst/rate)*2)) "
        "if tokens>=1.0 then "
        "tokens=tokens-1.0 "
        "redis.call('HMSET',key,'tokens',tostring(tokens),'ts',tostring(ts)) "
        "redis.call('EXPIRE',key,ttl) "
        "return math.floor(tokens) "
        "else "
        "local need=math.ceil(((1.0-tokens)/rate)*1000.0) "
        "redis.call('HMSET',key,'tokens',tostring(tokens),'ts',tostring(ts)) "
        "redis.call('EXPIRE',key,ttl) "
        "return -math.max(1,need) end";

    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto rate_str = std::format("{:.6f}", rate_per_second);
    const auto burst_str = std::format("{:.6f}", burst);
    const auto now_str = std::to_string(now_ms);
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 3> args{rate_str, burst_str, now_str};

    const auto res = co_await redis_->eval_integer(token_bucket_script, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};

    const auto limit = static_cast<std::int64_t>(burst);
    if (*res >= 0)
        co_return rate_limit_decision{
            .allowed = true,
            .limit = limit,
            .remaining = *res,
            .retry_after_seconds = 0,
        };

    const auto retry_sec = std::max<std::int64_t>(1, (-*res + 999) / 1000);
    co_return rate_limit_decision{
        .allowed = false,
        .limit = limit,
        .remaining = 0,
        .retry_after_seconds = retry_sec,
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

} // namespace cnetboot::framework::web
