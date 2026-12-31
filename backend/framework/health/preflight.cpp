module cnetboot.framework.health.preflight;

import std;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.security.permission_sync;

namespace cnetboot::framework::health {
namespace {

constexpr std::size_t min_prod_jwt_secret_bytes = 32;

[[nodiscard]] auto is_placeholder_secret(std::string_view secret) noexcept -> bool
{
    return secret.empty() || secret.contains("${") || secret == "changeme" || secret == "secret" ||
        secret == "dev-secret";
}

} // namespace

auto parse_runtime_profile(std::string_view text) -> std::expected<runtime_profile, std::string>
{
    if (text == "dev_memory" || text == "dev")
        return runtime_profile::dev_memory;
    if (text == "prod_durable" || text == "prod")
        return runtime_profile::prod_durable;
    return std::unexpected{
        std::format("unknown runtime_profile '{}' (expected 'dev_memory' or 'prod_durable')", text)
    };
}

auto to_string(runtime_profile profile) noexcept -> std::string_view
{
    switch (profile)
    {
        case runtime_profile::dev_memory:
            return "dev_memory";
        case runtime_profile::prod_durable:
            return "prod_durable";
    }
    return "prod_durable";
}

auto preflight_report::ok() const noexcept -> bool
{
    for (const auto& item : items)
    {
        if (item.fatal && !item.passed)
            return false;
    }
    return true;
}

auto preflight_report::failure_count() const noexcept -> std::size_t
{
    std::size_t count = 0;
    for (const auto& item : items)
    {
        if (item.fatal && !item.passed)
            ++count;
    }
    return count;
}

auto preflight_report::to_text() const -> std::string
{
    std::string out = std::format(
        "cnetBoot Preflight Report (profile={}, status={})\n",
        to_string(profile),
        ok() ? "PASS" : "FAIL");
    for (const auto& item : items)
    {
        const std::string_view tag = item.passed ? "PASS" : (item.fatal ? "FAIL" : "WARN");
        out += std::format("  [{}] {}: {}\n", tag, item.name, item.detail);
        if (!item.passed && !item.remediation.empty())
            out += std::format("         fix: {}\n", item.remediation);
    }
    return out;
}

auto preflight_report::to_json() const -> cnetmod::json::document
{
    auto checks = cnetmod::json::array();
    for (const auto& item : items)
    {
        checks.get_array().push_back(
            cnetmod::json::object({
                {"name", item.name},
                {"passed", item.passed},
                {"fatal", item.fatal},
                {"detail", item.detail},
                {"remediation", item.remediation},
            }));
    }
    return cnetmod::json::object({
        {"profile", std::string{to_string(profile)}},
        {"ok", ok()},
        {"failures", static_cast<std::int64_t>(failure_count())},
        {"checks", std::move(checks)},
    });
}

auto run_preflight_checks(const preflight_input& input) -> preflight_report
{
    preflight_report report{.profile = input.profile};
    const bool is_prod = (input.profile == runtime_profile::prod_durable);

    // 1. Route uniqueness & RBAC / explicit-anonymous security audit
    if (input.routes != nullptr)
    {
        const auto audit = cnetboot::security::verify_route_security(*input.routes);
        if (audit.ok())
        {
            report.items.push_back({
                .name = "route_security_audit",
                .passed = true,
                .fatal = true,
                .detail = std::format(
                    "total={} rbac={} anonymous={} auth_only={}",
                    audit.total_routes,
                    audit.rbac_routes,
                    audit.anonymous_routes,
                    audit.authenticated_only_routes),
            });
        }
        else
        {
            report.items.push_back({
                .name = "route_security_audit",
                .passed = false,
                .fatal = true,
                .detail = std::format(
                    "{} duplicate route(s) detected (first: {})",
                    audit.duplicate_routes.size(),
                    audit.duplicate_routes.front()),
                .remediation = "Remove duplicate HTTP method + path registrations across modules.",
            });
        }
    }

    // 2. JWT signing secret entropy check
    const bool jwt_ok = !is_placeholder_secret(input.jwt_secret) &&
        input.jwt_secret.size() >= min_prod_jwt_secret_bytes;
    report.items.push_back({
        .name = "jwt_secret_strength",
        .passed = jwt_ok,
        .fatal = is_prod,
        .detail = jwt_ok ? std::format("configured ({} bytes)", input.jwt_secret.size())
                         : std::format(
                               "weak or unresolved JWT secret ({} bytes; minimum {} in prod_durable)",
                               input.jwt_secret.size(),
                               min_prod_jwt_secret_bytes),
        .remediation = jwt_ok ? ""
                              : "Set CNETBOOT_JWT_SECRET to a high-entropy secret of at least 32 bytes.",
    });

    // 3. CORS origin policy check (forbid wildcard '*' in production)
    bool has_wildcard = false;
    for (const auto& origin : input.cors_allow_origins)
    {
        if (origin == "*")
        {
            has_wildcard = true;
            break;
        }
    }
    const bool cors_ok = !input.cors_allow_origins.empty() && (!is_prod || !has_wildcard);
    report.items.push_back({
        .name = "cors_origin_policy",
        .passed = cors_ok,
        .fatal = is_prod,
        .detail = cors_ok ? std::format("{} explicit origin rule(s)", input.cors_allow_origins.size())
                          : (has_wildcard ? "wildcard '*' origin is forbidden under prod_durable"
                                          : "cors_allow_origins is empty"),
        .remediation = cors_ok
            ? ""
            : "Set platform.cors_allow_origins in application.yaml to explicit HTTPS origins.",
    });

    // 4. Durable persistence contract (zero silent in-memory fallback in prod_durable)
    std::vector<std::string_view> missing_durable;
    if (!input.durable_saas_store)
        missing_durable.push_back("mysql_tenant_capsule_sync");
    if (!input.durable_billing_store)
        missing_durable.push_back("billing_mapper");
    if (!input.durable_gas_bank)
        missing_durable.push_back("redis_gas_bank");

    if (!input.durable_object_storage)
        missing_durable.push_back("persistent_object_storage");
    const bool durable_ok = missing_durable.empty();
    std::string missing_list;
    for (std::size_t i = 0; i < missing_durable.size(); ++i)
    {
        if (i > 0)
            missing_list += ", ";
        missing_list += missing_durable[i];
    }
    report.items.push_back({
        .name = "durable_persistence_contract",
        .passed = durable_ok,
        .fatal = is_prod,
        .detail = durable_ok ? "durable database, gas and object storage configured"
                             : std::format("persistence not confirmed for: {}", missing_list),
        .remediation = durable_ok
            ? ""
            : "Configure MySQL, Redis and S3 or an explicitly persistent local volume.",
    });

    return report;
}

} // namespace cnetboot::framework::health
