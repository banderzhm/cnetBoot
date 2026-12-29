
module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.framework.web.rate_limit;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;

export namespace cnetboot::framework::web {

struct rate_limit_decision
{
    bool allowed{true};
    std::int64_t limit{0};
    std::int64_t remaining{0};
    std::int64_t retry_after_seconds{0};
};

class distributed_rate_limit_store
{
public:
    virtual ~distributed_rate_limit_store() = default;

    [[nodiscard]] virtual auto allow(
        std::string_view key, double rate_per_second, double burst)
        -> cnetmod::task<std::expected<rate_limit_decision, std::string>> = 0;
};


enum class rate_limit_policy
{
    login,
    ai,
};


struct rate_limited
{
    rate_limit_policy policy{};
};


struct rate_limit_rule
{
    double rate_per_second{1.0};
    double burst{5.0};
};


struct rate_limit_rules
{
    rate_limit_rule login{.rate_per_second = 0.2, .burst = 5.0};
    rate_limit_rule ai{.rate_per_second = 0.05, .burst = 3.0};
};


struct edge_options
{

    std::vector<std::string> trusted_proxies;
    rate_limit_rules rate_limits;
};


inline constexpr std::string_view edge_section_name{"edge"};


[[nodiscard]] auto validate_edge_options(const edge_options& options)
    -> std::expected<void, std::string>;


[[nodiscard]] auto with_rate_limit(cnetmod::http::endpoint_metadata metadata,
    rate_limit_policy policy) -> cnetmod::http::endpoint_metadata;


[[nodiscard]] auto client_ip(const cnetmod::http::request_context& request,
    const edge_options& options) -> std::string;


[[nodiscard]] auto rate_limit_middleware(const edge_options& options)
    -> cnetmod::http::middleware_fn;

[[nodiscard]] auto distributed_rate_limit_middleware(
    const edge_options& options,
    std::shared_ptr<distributed_rate_limit_store> store)
    -> cnetmod::http::middleware_fn;

/**
 * @brief Open-ended named rate-limit metadata for downstream applications that
 *        declare domain-specific policies beyond built-in login/ai buckets.
 */
struct named_rate_limited
{
    std::string policy;
};

[[nodiscard]] auto with_named_rate_limit(cnetmod::http::endpoint_metadata metadata,
    std::string policy) -> cnetmod::http::endpoint_metadata;

[[nodiscard]] auto validate_rate_limit_rule(const rate_limit_rule& rule,
    std::string_view name) -> std::expected<void, std::string>;

[[nodiscard]] auto named_rate_limit_middleware(
    std::vector<std::string> trusted_proxies,
    std::unordered_map<std::string, rate_limit_rule> rules,
    std::function<void(cnetmod::http::request_context&)> on_limited = {})
    -> cnetmod::http::middleware_fn;

} // namespace cnetboot::framework::web

CNETMOD_JSON(cnetboot::framework::web::rate_limit_rule,
    CNETMOD_JSON_FIELD(rate_per_second),
    CNETMOD_JSON_FIELD(burst))

CNETMOD_JSON(cnetboot::framework::web::rate_limit_rules,
    CNETMOD_JSON_FIELD(login),
    CNETMOD_JSON_FIELD(ai))

CNETMOD_JSON(cnetboot::framework::web::edge_options,
    CNETMOD_JSON_FIELD(trusted_proxies),
    CNETMOD_JSON_FIELD(rate_limits))
