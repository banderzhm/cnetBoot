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
        app_name, app_name, app_name, app_name, app_name, app_name, app_name);
}

void print_version(std::string_view app_name, bool json_output)
{
    if (json_output)
    {
        std::println(
            "{{\"name\":\"{}\",\"version\":\"{}\",\"git_sha\":\"{}\",\"build_time\":\"{}\",\"mq_backends\":\"{}\"}}",
            app_name, CNETBOOT_VERSION_STR, CNETBOOT_GIT_SHA_STR, CNETBOOT_BUILD_TIME_STR, CNETBOOT_MQ_BACKENDS_STR);
        return;
    }
    std::println(
        "{} {} (git {}, built {}, mq={})",
        app_name, CNETBOOT_VERSION_STR, CNETBOOT_GIT_SHA_STR, CNETBOOT_BUILD_TIME_STR, CNETBOOT_MQ_BACKENDS_STR);
}

struct offline_contract_bundle
{
    cnetmod::http::router routes;
    std::shared_ptr<web::openapi_builder> openapi;
};

[[nodiscard]] auto build_full_catalog(const bootstrap_options& options)
    -> std::vector<std::shared_ptr<cnetboot_module>>
{
    std::vector<std::shared_ptr<cnetboot_module>> catalog;
    if (options.kernel_only)
    {
        catalog.push_back(std::make_shared<platform_module>(
            true, options.api_title, options.api_version));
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

[[nodiscard]] auto validate_catalog(std::vector<std::shared_ptr<cnetboot_module>>& catalog)
    -> bool
{
    std::set<std::string> names{"rpc_stream_registry"};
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
        for (const auto& dep : required) deps.get_array().emplace_back(names.at(dep));
        modules.get_array().push_back(cnetmod::json::object({
            {"name", std::string{module.name()}}, {"requires", std::move(deps)}}));
    }
    return cnetmod::json::object({{"modules", std::move(modules)}, {"rpc", web::wire::enabled()}});
}

[[nodiscard]] auto build_offline_contract_bundle(
    const std::vector<std::shared_ptr<cnetboot_module>>& catalog,
    const bootstrap_options& options) -> offline_contract_bundle
{
    offline_contract_bundle bundle;
    bundle.openapi = std::make_shared<web::openapi_builder>(
        web::openapi_info{.title = options.api_title, .version = options.api_version});

    const offline_contract_context ctx{
        .routes = bundle.routes,
        .openapi = bundle.openapi,
        .capsules = std::make_shared<saas::tenant_capsule_store>(),
        .workspaces = std::make_shared<saas::workspace_directory>(),
    };
    for (const auto& mod : catalog)
        mod->declare_offline_contract(ctx);
    if (options.declare_native_offline_contract)
        options.declare_native_offline_contract(ctx);
    return bundle;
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
            first == "--help" || first == "-h" || first == "help" ||
            first == "--version" || first == "-v" || first == "version")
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

    for (; i < argc; ++i)
    {
        const std::string_view arg{argv[i]};
        if ((arg == "--config" || arg == "-c") && i + 1 < argc)
            cli.config_file = argv[++i];
        else if ((arg == "--out" || arg == "-o") && i + 1 < argc)
            cli.output_dir = argv[++i];
        else if (arg == "--profile" && i + 1 < argc)
            cli.profile_override = argv[++i];
        else if (arg == "--json")
            cli.json_output = true;
        else if (arg == "--help" || arg == "-h")
            cli.command = "--help";
        else if (arg == "--version" || arg == "-v")
            cli.command = "--version";
    }
    return cli;
}

auto run(std::string configuration_file, const bootstrap_options& options) -> int
{
    auto builder = app::application_builder{options.app_name}
                       .configuration_file(configuration_file)
                       .enable_auto_configuration();
    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog)) return 1;
    register_modules(builder, catalog, false);
    if (options.register_native_modules)
        options.register_native_modules(builder);

    auto finalizer = std::make_shared<stream_registry>();
    finalizer->verify = [catalog = std::move(catalog), options](
        const cnetmod::http::router& routes, const web::openapi_builder& live)
        -> std::expected<void, std::string>
    {
        const auto offline = build_offline_contract_bundle(catalog, options);
        if (web::wire::export_proto(routes) != web::wire::export_proto(offline.routes))
            return std::unexpected{"Live RPC methods differ from the offline Protobuf contract"};
        const auto expected = cnetmod::json::write_document(offline.openapi->build_document());
        const auto actual = cnetmod::json::write_document(live.build_document());
        if (!expected || !actual || *expected != *actual)
            return std::unexpected{"Live OpenAPI schema differs from the offline contract"};
        return {};
    };
    builder.add_module(std::move(finalizer));
    auto host = builder.build();
    if (!host)
    {
        logger::critical{"{}: application build failed: {}",
            options.app_name, host.error().describe()};
        return 1;
    }

    // Publish only validated, runtime-safe sections through the native host.
    const auto enabled = [](const char* name) {
        const auto* flag = std::getenv(name);
        return flag && std::string_view{flag} == "1";
    };
    const bool watch_config = enabled("CNETBOOT_WATCH_CONFIG");
    std::jthread watcher;
    if (watch_config || enabled("CNETBOOT_WATCH_LOG_LEVEL"))
    {
        std::error_code ec;
        auto stamp = std::filesystem::last_write_time(configuration_file, ec);
        const auto stats = host->components().shared<reload_stats>();
        watcher = std::jthread([&host, stats, watch_config, file = std::filesystem::path{configuration_file}, stamp]
            (std::stop_token stop) mutable {
            while (!stop.stop_requested())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{250});
                if (stop.stop_requested() || host->state() != app::application_state::running) continue;
                std::error_code error;
                auto changed = std::filesystem::last_write_time(file, error);
                if (error || changed == stamp) continue;
                stamp = changed;
                if (watch_config)
                {
                    const auto result = host->reload_configuration();
                    if (!result)
                    {
                        ++stats->rejected;
                        logger::warn{"Configuration reload rejected"};
                        continue;
                    }
                    stats->restart_required.store(result->restart_required);
                    if (result->applied)
                    {
                        ++stats->applied;
                        logger::info{"Applied runtime-safe configuration changes"};
                    }
                    if (result->restart_required)
                        logger::warn{"Validated configuration, some settings require restart"};
                    continue;
                }
                auto candidate = app::load_configuration(file);
                if (!candidate || !app::validate_configuration(*candidate))
                {
                    logger::warn{"Rejected log level reload: invalid configuration"};
                    continue;
                }
                logger::set_level(candidate->logging.level);
                logger::info{"Reloaded logging.level from configuration file"};
            }
        });
    }
    if (const auto served = host->run(); !served)
    {
        logger::critical{"{}: application run failed: {}",
            options.app_name, served.error().message()};
        return 1;
    }
    return 0;
}

auto run_doctor(const cli_invocation& cli, const bootstrap_options& options) -> int
{
    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog)) return 1;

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
        config_validation_error = std::format("Configuration file not found or unreadable: {}", cli.config_file);
    }
    else
    {
        auto loaded = app::load_configuration(std::filesystem::path{cli.config_file});
        if (!loaded)
        {
            config_validation_error =
                std::format("YAML load failed: {}", loaded.error().message);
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
                        storage_enabled = opts->backend == "s3" || (opts->backend == "local" && opts->persistent_volume);
                }
                const auto* env = std::getenv("CNETBOOT_PROFILE");
                if ((!env || !*env) &&
                    !platform->runtime_profile.empty())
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
        std::erase_if(report.items, [](const auto& item) { return item.name == "durable_persistence_contract"; });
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
            check.remediation = "Configure MySQL, Redis and S3 or storage.persistent_volume, then verify /health/ready at runtime.";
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
            .detail = std::format(
                "Configuration validated for {} modules",
                catalog.size()),
        });
    }

    if (cli.json_output)
        std::println("{}", cnetmod::json::write_document(report.to_json()).value_or("{}"));
    else
        std::print("{}", report.to_text());
    return report.ok() ? 0 : 1;
}

auto run_export_artifacts(const cli_invocation& cli,
    const bootstrap_options& options) -> int
{
    std::error_code ec;
    const std::filesystem::path out_dir{cli.output_dir};
    std::filesystem::create_directories(out_dir, ec);
    if (ec)
    {
        std::println(std::cerr, "cnetboot export-artifacts: failed to create '{}': {}",
            cli.output_dir, ec.message());
        return 1;
    }

    auto catalog = build_full_catalog(options);
    if (!validate_catalog(catalog)) return 1;
    const auto bundle = build_offline_contract_bundle(catalog, options);
    const auto openapi_json = cnetmod::json::write_document(bundle.openapi->build_document());
    if (!openapi_json) return 1;
    const auto ts_sdk = web::emit_typescript_sdk(*bundle.openapi);
    const auto catalog_perms = cnetboot::security::extract_permission_catalog(bundle.routes);
    const auto rbac_sql = cnetboot::security::render_permission_seed_sql(catalog_perms);

    auto write_text = [&](std::string_view filename, std::string_view content) -> bool
    {
        const auto target = out_dir / filename;
        std::ofstream out{target, std::ios::binary | std::ios::trunc};
        if (!out)
        {
            std::println(std::cerr, "cnetboot export-artifacts: cannot write '{}'", target.string());
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        if (!out) return false;
        std::println("  exported {} ({} bytes)", target.string(), content.size());
        return static_cast<bool>(out);
    };

    std::println("cnetBoot offline contract export -> {}", out_dir.string());
    const auto modules = cnetmod::json::write_document(describe_catalog(catalog));
    if (!modules || !write_text("modules.json", *modules) ||
        !write_text("openapi.json", *openapi_json) ||
        !write_text("client.ts", ts_sdk) ||
        !write_text("rbac_seed.sql", rbac_sql) ||
        !write_text("cnetboot.proto", web::wire::export_proto(bundle.routes)))
    {
        return 1;
    }
    std::println("Done ({} RBAC permissions cataloged).", catalog_perms.size());
    return 0;
}

auto dispatch_cli(int argc, char** argv, const bootstrap_options& options) -> int
{
    const auto cli = parse_cli(argc, argv);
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
        if (!validate_catalog(catalog)) return 1;
        const auto json = cnetmod::json::write_document(describe_catalog(catalog));
        if (!json) return 1;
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
