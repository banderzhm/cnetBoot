module cnetboot.bootstrap.application;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.bootstrap.modules;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.health.preflight;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.wire;
import cnetboot.framework.web.ts_sdk_emitter;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace health = cnetboot::framework::health;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

#ifndef CNETBOOT_VERSION_STR
#define CNETBOOT_VERSION_STR "0.1.0"
#endif
#ifndef CNETBOOT_GIT_SHA_STR
#define CNETBOOT_GIT_SHA_STR "unknown"
#endif
#ifndef CNETBOOT_BUILD_TIME_STR
#define CNETBOOT_BUILD_TIME_STR "unknown"
#endif
#ifndef CNETBOOT_MQ_BACKENDS_STR
#define CNETBOOT_MQ_BACKENDS_STR "outbox,redis_stream"
#endif

void print_help(std::string_view app_name)
{
    std::println(
        "{} - Self-verifying single-binary platform (powered by cnetBoot)\n"
        "\n"
        "Usage:\n"
        "  {} [serve] [--config <path>]         Start HTTP server with boot preflight BIT\n"
        "  {} doctor [--config <path>]          Run full YAML config & preflight diagnostics\n"
        "            [--profile <name>]         Override runtime_profile (dev_memory|prod_durable)\n"
        "            [--json]                   Emit machine-readable JSON report\n"
        "  {} modules                           Print ordered dependencies as JSON\n"
        "  {} export-artifacts [--out <dir>]    Export openapi.json, client.ts, rbac_seed.sql offline\n"
        "  {} --version [--json]                Print build version, git SHA, timestamp, and MQ protocols\n"
        "  {} --help                            Show this help message",
        app_name,
        app_name,
        app_name,
        app_name,
        app_name,
        app_name,
        app_name);
}

void print_version(std::string_view app_name, bool json_output)
{
    if (json_output)
    {
        std::println(
            "{{\"name\":\"{}\",\"version\":\"{}\",\"git_sha\":\"{}\",\"build_time\":\"{}\",\"mq_backends\":"
            "\"{}\"}}",
            app_name,
            CNETBOOT_VERSION_STR,
            CNETBOOT_GIT_SHA_STR,
            CNETBOOT_BUILD_TIME_STR,
            CNETBOOT_MQ_BACKENDS_STR);
        return;
    }
    std::println(
        "{} {} (git {}, built {}, mq={})",
        app_name,
        CNETBOOT_VERSION_STR,
        CNETBOOT_GIT_SHA_STR,
        CNETBOOT_BUILD_TIME_STR,
        CNETBOOT_MQ_BACKENDS_STR);
}

[[nodiscard]] auto build_full_catalog(const bootstrap_options& options)
    -> std::vector<std::shared_ptr<cnetboot_module>>
{
    std::vector<std::shared_ptr<cnetboot_module>> catalog;
    if (options.kernel_only)
    {
        catalog.push_back(std::make_shared<platform_module>(true, options.api_title, options.api_version));
    }
    else
    {
        catalog = make_module_catalog();
        for (const auto& mod : catalog)
        {
            if (auto* plat = dynamic_cast<platform_module*>(mod.get()))
                plat->set_api_info(options.api_title, options.api_version);
        }
    }
    if (auto* root = dynamic_cast<platform_module*>(catalog.front().get()))
        root->configure_starters(options.configure_starters);
    if (options.extra_modules)
    {
        for (auto& mod : options.extra_modules())
        {
            catalog.push_back(std::move(mod));
        }
    }
    return catalog;
}

[[nodiscard]] auto validate_catalog(std::vector<std::shared_ptr<cnetboot_module>>& catalog) -> bool
{
    std::set<std::string> names{"host_finalizer"};
    for (const auto& mod : catalog)
    {
        if (!mod || mod->name().empty() || !names.emplace(mod->name()).second)
        {
            std::println(std::cerr, "Null, unnamed or duplicate module: {}", mod ? mod->name() : "<null>");
            return false;
        }
    }
    std::set<std::type_index> ready;
    for (auto pos = catalog.begin(); pos != catalog.end(); ++pos)
    {
        auto next = std::find_if(pos, catalog.end(), [&](const auto& mod) {
            return std::ranges::all_of(mod->requirements(), [&](auto dep) { return ready.contains(dep); });
        });
        if (next == catalog.end())
        {
            std::println(std::cerr, "Missing or cyclic dependencies for module {}", (*pos)->name());
            return false;
        }
        std::rotate(pos, next, next + 1);
        const auto& module = **pos;
        ready.insert(typeid(module));
    }
    return true;
}

auto describe_catalog(const std::vector<std::shared_ptr<cnetboot_module>>& catalog)
    -> cnetmod::json::document
{
    auto modules = cnetmod::json::array();
    std::map<std::type_index, std::string> names;
    for (const auto& item : catalog)
    {
        const auto& module = *item;
        names.emplace(typeid(module), module.name());
        auto deps = cnetmod::json::array();
        const auto required = module.requirements();
        if (module.name() != "platform" &&
            std::ranges::find(required, std::type_index{typeid(platform_module)}) == required.end())
            deps.get_array().emplace_back("platform");
        for (const auto& dep : required)
            deps.get_array().emplace_back(names.at(dep));
        modules.get_array().push_back(
            cnetmod::json::object({{"name", std::string{module.name()}}, {"requires", std::move(deps)}}));
    }
    return cnetmod::json::object({{"modules", std::move(modules)}, {"rpc", web::wire::enabled()}});
}

} // namespace

auto parse_cli(int argc, char** argv) -> cli_invocation
{
    cli_invocation cli;
    int i = 1;
    if (i < argc)
    {
        const std::string_view first{argv[i]};
        if (first == "serve" || first == "doctor" || first == "modules" || first == "export-artifacts" ||
            first == "--help" || first == "-h" || first == "help" || first == "--version" ||
            first == "-v" || first == "version")
        {
            if (first == "-h" || first == "help")
                cli.command = "--help";
            else if (first == "-v" || first == "version")
                cli.command = "--version";
            else
                cli.command = std::string{first};
            ++i;
        }
        else if (!first.starts_with('-'))
        {
            cli.config_file = std::string{first};
            ++i;
        }
    }

    std::set<std::string> seen;
    for (; i < argc; ++i)
    {
        const std::string_view arg{argv[i]};
        if (arg == "--help" || arg == "-h")
        {
            cli.command = "--help";
            continue;
        }
        if (arg == "--version" || arg == "-v")
        {
            cli.command = "--version";
            continue;
        }
        const auto key = arg == "-c" ? "--config" : arg == "-o" ? "--out" : arg;
        const bool valid = (key == "--config" && (cli.command == "serve" || cli.command == "doctor")) ||
            (key == "--out" && cli.command == "export-artifacts") ||
            (key == "--profile" && cli.command == "doctor") ||
            (key == "--json" && (cli.command == "--version" || cli.command == "doctor"));
        if (!valid || !seen.emplace(key).second)
            throw std::invalid_argument(
                std::format("Invalid or repeated option '{}' for {}", arg, cli.command));
        if (key == "--json")
        {
            cli.json_output = true;
            continue;
        }
        if (++i >= argc || !argv[i][0] || argv[i][0] == '-')
            throw std::invalid_argument(std::format("Missing value for '{}'", arg));
        if (key == "--config")
            cli.config_file = argv[i];
        else if (key == "--out")
            cli.output_dir = argv[i];
        else
            cli.profile_override = argv[i];
    }
    return cli;
}

auto run(std::string configuration_file, const bootstrap_options& options) -> int
{
    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog))
        return 1;
    return run_catalog(std::move(configuration_file), std::move(catalog), options);
}

auto run_doctor(const cli_invocation& cli, const bootstrap_options& options) -> int
{
    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog))
        return 1;

    // 1. Load YAML via cnetmod's real configuration loader (with env expansion)
    //    and execute every module's strong-typed configure_options() validators.
    std::string effective_profile{"dev_memory"};
    std::string jwt_secret;
    std::vector<std::string> cors_origins{"*"};
    std::string config_validation_error;
    bool mysql_enabled = false;
    bool redis_enabled = false;
    bool storage_enabled = false;
    const auto* root = dynamic_cast<platform_module*>(catalog.front().get());
    const bool kernel = root && root->kernel_only();

    if (const auto* env_profile = std::getenv("CNETBOOT_PROFILE");
        env_profile != nullptr && *env_profile != '\0')
    {
        effective_profile = env_profile;
    }
    if (const auto* env_jwt = std::getenv("CNETBOOT_JWT_SECRET"); env_jwt != nullptr)
        jwt_secret = env_jwt;

    std::error_code file_error;
    if (cli.config_file.empty() || !std::filesystem::is_regular_file(cli.config_file, file_error))
    {
        config_validation_error = std::format(
            "Configuration file not found or unreadable: {}",
            cli.config_file);
    }
    else
    {
        auto loaded = app::load_configuration(std::filesystem::path{cli.config_file});
        if (!loaded)
        {
            config_validation_error = std::format("YAML load failed: {}", loaded.error().message);
        }
        else
        {
            if (jwt_secret.empty())
                jwt_secret = loaded->security.jwt.secret;

            for (const auto& [key, service] : loaded->services)
            {
                if (!service.enabled || service.instance != "primary")
                    continue;
                mysql_enabled |= service.name == "mysql";
                redis_enabled |= service.name == "redis";
            }

            app::options_registry options;
            for (const auto& mod : catalog)
                mod->configure_options(options);

            if (auto bound = options.bind(*loaded); !bound)
            {
                config_validation_error = bound.error().describe();
            }
            else if (const auto platform = options.current<platform_options>("platform"))
            {
                if (!kernel)
                {
                    using namespace cnetboot::framework::config;
                    if (auto opts = options.current<storage_options>(storage_section_name))
                        storage_enabled = opts->backend == "s3" ||
                            (opts->backend == "local" && opts->persistent_volume);
                }
                const auto* env = std::getenv("CNETBOOT_PROFILE");
                if ((!env || !*env) && !platform->runtime_profile.empty())
                {
                    effective_profile = platform->runtime_profile;
                }
                if (!platform->cors_allow_origins.empty())
                    cors_origins = platform->cors_allow_origins;
            }
        }
    }

    const std::string profile_text = cli.profile_override.value_or(effective_profile);
    const auto parsed_profile = health::parse_runtime_profile(profile_text);
    if (!parsed_profile)
    {
        std::println(std::cerr, "cnetboot doctor: {}", parsed_profile.error());
        return 2;
    }

    const auto bundle = build_offline_contract_bundle(catalog, options);
    auto report = health::run_preflight_checks({
        .profile = *parsed_profile,
        .jwt_secret = jwt_secret,
        .cors_allow_origins = cors_origins,
        .durable_saas_store = mysql_enabled,
        .durable_billing_store = mysql_enabled,
        .durable_gas_bank = redis_enabled,
        .durable_object_storage = storage_enabled,
        .routes = &bundle.routes,
    });

    if (kernel)
        std::erase_if(report.items, [](const auto& item) {
            return item.name == "durable_persistence_contract";
        });
    for (auto& check : report.items)
    {
        if (check.name != "durable_persistence_contract")
            continue;
        check.detail = std::format(
            "Offline configuration only: primary MySQL {}, primary Redis {}, object storage {}. "
            "Runtime wiring, storage and connectivity not checked.",
            mysql_enabled ? "enabled" : "missing or disabled",
            redis_enabled ? "enabled" : "missing or disabled",
            storage_enabled ? "persistent" : "unconfirmed");
        if (!check.passed)
            check.remediation = "Configure MySQL, Redis and S3 or storage.persistent_volume, then verify "
                                "/health/ready at runtime.";
    }

    if (!config_validation_error.empty())
    {
        report.items.push_back({
            .name = "module_options_validation",
            .passed = false,
            .fatal = true,
            .detail = config_validation_error,
            .remediation = "Fix the invalid YAML configuration section before deployment.",
        });
    }
    else
    {
        report.items.push_back({
            .name = "module_options_validation",
            .passed = true,
            .fatal = true,
            .detail = std::format("Configuration validated for {} modules", catalog.size()),
        });
    }

    if (cli.json_output)
        std::println("{}", cnetmod::json::write_document(report.to_json()).value_or("{}"));
    else
        std::print("{}", report.to_text());
    return report.ok() ? 0 : 1;
}

auto run_export_artifacts(const cli_invocation& cli, const bootstrap_options& options) -> int
{
    std::error_code ec;
    const std::filesystem::path out_dir{cli.output_dir};
    std::filesystem::create_directories(out_dir, ec);
    if (ec)
    {
        std::println(
            std::cerr,
            "cnetboot export-artifacts: failed to create '{}': {}",
            cli.output_dir,
            ec.message());
        return 1;
    }

    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog))
        return 1;
    const auto bundle = build_offline_contract_bundle(catalog, options);
    const auto openapi_json = cnetmod::json::write_document(bundle.openapi->build_document());
    if (!openapi_json)
        return 1;
    const auto ts_sdk = web::emit_typescript_sdk(*bundle.openapi);
    const auto catalog_perms = cnetboot::security::extract_permission_catalog(bundle.routes);
    const auto rbac_sql = cnetboot::security::render_permission_seed_sql(catalog_perms);

    auto write_text = [&](std::string_view filename, std::string_view content) -> bool {
        const auto target = out_dir / filename;
        std::ofstream out{target, std::ios::binary | std::ios::trunc};
        if (!out)
        {
            std::println(std::cerr, "cnetboot export-artifacts: cannot write '{}'", target.string());
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        if (!out)
            return false;
        std::println("  exported {} ({} bytes)", target.string(), content.size());
        return static_cast<bool>(out);
    };

    std::println("cnetBoot offline contract export -> {}", out_dir.string());
    const auto modules = cnetmod::json::write_document(describe_catalog(catalog));
    if (!modules || !write_text("modules.json", *modules) || !write_text("openapi.json", *openapi_json) ||
        !write_text("client.ts", ts_sdk) || !write_text("rbac_seed.sql", rbac_sql) ||
        !write_text("cnetboot.proto", web::wire::export_proto(bundle.routes)))
    {
        return 1;
    }
    std::println("Done ({} RBAC permissions cataloged).", catalog_perms.size());
    return 0;
}

auto dispatch_cli(int argc, char** argv, const bootstrap_options& options) -> int
{
    cli_invocation cli;
    try
    {
        cli = parse_cli(argc, argv);
    }
    catch (const std::invalid_argument& error)
    {
        std::println(std::cerr, "{}: {}", options.app_name, error.what());
        return 2;
    }
    if (cli.command == "--help")
    {
        print_help(options.app_name);
        return 0;
    }
    if (cli.command == "--version")
    {
        print_version(options.app_name, cli.json_output);
        return 0;
    }
    if (cli.command == "modules")
    {
        auto catalog = build_full_catalog(options);
        if (!validate_catalog(catalog))
            return 1;
        const auto json = cnetmod::json::write_document(describe_catalog(catalog));
        if (!json)
            return 1;
        std::println("{}", *json);
        return 0;
    }
    if (cli.command == "doctor")
        return run_doctor(cli, options);
    if (cli.command == "export-artifacts")
        return run_export_artifacts(cli, options);
    return run(cli.config_file, options);
}

} // namespace cnetboot::bootstrap
