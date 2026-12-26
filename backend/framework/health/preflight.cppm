/**
 * @brief Runtime profile contract and boot-time preflight self-verification
 *        engine (Built-In Test) for fail-closed production launches.
 */
export module cnetboot.framework.health.preflight;

import std;
import cnetmod.json;
import cnetmod.protocol.http;

export namespace cnetboot::framework::health {

enum class runtime_profile
{
    dev_memory,
    prod_durable,
};

[[nodiscard]] auto parse_runtime_profile(std::string_view text)
    -> std::expected<runtime_profile, std::string>;

[[nodiscard]] auto to_string(runtime_profile profile) noexcept -> std::string_view;

struct preflight_check_item
{
    std::string name;
    bool passed{true};
    bool fatal{true};
    std::string detail;
    std::string remediation;
};

struct preflight_report
{
    runtime_profile profile{runtime_profile::prod_durable};
    std::vector<preflight_check_item> items;

    [[nodiscard]] auto ok() const noexcept -> bool;
    [[nodiscard]] auto failure_count() const noexcept -> std::size_t;
    [[nodiscard]] auto to_text() const -> std::string;
    [[nodiscard]] auto to_json() const -> cnetmod::json::document;
};

struct preflight_input
{
    runtime_profile profile{runtime_profile::prod_durable};
    std::string jwt_secret;
    std::vector<std::string> cors_allow_origins;
    bool durable_saas_store{false};
    bool durable_billing_store{false};
    bool durable_gas_bank{false};
    bool durable_object_storage{false};
    const cnetmod::http::router* routes{nullptr};
};

/// Evaluates all boot-time security, persistence, and routing contracts.
[[nodiscard]] auto run_preflight_checks(const preflight_input& input)
    -> preflight_report;

} // namespace cnetboot::framework::health
