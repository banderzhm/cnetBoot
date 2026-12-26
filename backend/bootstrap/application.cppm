export module cnetboot.bootstrap.application;

import std;

export namespace cnetboot::bootstrap {

struct cli_invocation
{
    std::string command{"serve"};
    std::string config_file{"application.yaml"};
    std::string output_dir{"dist"};
    std::optional<std::string> profile_override;
    bool json_output{false};
};

[[nodiscard]] auto parse_cli(int argc, char** argv) -> cli_invocation;

[[nodiscard]] auto run(std::string configuration_file) -> int;

[[nodiscard]] auto run_doctor(const cli_invocation& cli) -> int;

[[nodiscard]] auto run_export_artifacts(const cli_invocation& cli) -> int;

[[nodiscard]] auto dispatch_cli(int argc, char** argv) -> int;

} // namespace cnetboot::bootstrap
