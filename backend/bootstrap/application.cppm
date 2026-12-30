export module cnetboot.bootstrap.application;

import std;
import cnetmod.application;
import cnetboot.bootstrap.modules;

export namespace cnetboot::bootstrap {

using module_catalog_factory =
    std::function<std::vector<std::shared_ptr<cnetboot_module>>()>;

using native_module_registrar =
    std::function<void(cnetmod::application::application_builder&)>;

using native_offline_contract_declarator =
    std::function<void(const offline_contract_context&)>;

struct bootstrap_options
{
    std::string app_name{"cnetboot"};
    std::string api_title{"cnetBoot SaaS API"};
    std::string api_version{"1.0.0"};
    bool kernel_only{false};
    module_catalog_factory extra_modules;
    native_module_registrar register_native_modules;
    /// Optional offline contract hook paired with register_native_modules so
    /// doctor and export-artifacts stay consistent with runtime routes.
    native_offline_contract_declarator declare_native_offline_contract;
    starter_hook configure_starters;
};

struct cli_invocation
{
    std::string command{"serve"};
    std::string config_file{"application.yaml"};
    std::string output_dir{"dist"};
    std::optional<std::string> profile_override;
    bool json_output{false};
};

[[nodiscard]] auto parse_cli(int argc, char** argv) -> cli_invocation;

[[nodiscard]] auto run(std::string configuration_file,
    const bootstrap_options& options = {}) -> int;

[[nodiscard]] auto run_doctor(const cli_invocation& cli,
    const bootstrap_options& options = {}) -> int;

[[nodiscard]] auto run_export_artifacts(const cli_invocation& cli,
    const bootstrap_options& options = {}) -> int;

[[nodiscard]] auto dispatch_cli(int argc, char** argv,
    const bootstrap_options& options = {}) -> int;

} // namespace cnetboot::bootstrap
