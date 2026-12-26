module cnetboot.bootstrap.application;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.ai.controller.llm_routes;
import cnetboot.billing.controller.billing_routes;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.bootstrap.modules;
import cnetboot.chat.controller.chat_routes;
import cnetboot.chat.service.chat_service_factory;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.error;
import cnetboot.framework.health.preflight;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.ts_sdk_emitter;
import cnetboot.system.controller.auth_controller;
import cnetboot.system.controller.authorization_controller;
import cnetboot.system.controller.user_controller;
import cnetboot.system.service.user_service;
import cnetboot.tenant.controller.oidc_auth_routes;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.tenant.service.api_key_webhook;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace billing_mod = cnetboot::billing;
namespace health = cnetboot::framework::health;
namespace saas = cnetboot::framework::saas;
namespace tenant_mod = cnetboot::tenant;
namespace web = cnetboot::framework::web;

void print_help()
{
    std::println(
        "cnetboot_server - Self-verifying single-binary SaaS platform\n"
        "\n"
        "Usage:\n"
        "  cnetboot_server [serve] [--config <path>]         Start HTTP server with boot preflight BIT\n"
        "  cnetboot_server doctor [--config <path>]          Run preflight security & wiring diagnostics\n"
        "                         [--profile <name>]         Override runtime_profile (dev_memory|prod_durable)\n"
        "                         [--json]                   Emit machine-readable JSON report\n"
        "  cnetboot_server export-artifacts [--out <dir>]    Export openapi.json, client.ts, rbac_seed.sql offline\n"
        "  cnetboot_server --help                            Show this help message");
}

struct offline_contract_bundle
{
    cnetmod::http::router routes;
    std::shared_ptr<web::openapi_builder> openapi;
};

[[nodiscard]] auto build_offline_contract_bundle() -> offline_contract_bundle
{
    offline_contract_bundle bundle;
    bundle.openapi = std::make_shared<web::openapi_builder>(
        web::openapi_info{.title = "cnetBoot SaaS API", .version = "1.0.0"});

    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    auto api_keys = std::make_shared<tenant_mod::api_key_store>();
    auto workspaces = std::make_shared<saas::workspace_directory>();
    auto rails = std::make_shared<billing_mod::payment_rail_registry>();
    auto engine = std::make_shared<billing_mod::billing_engine>(*rails, capsules.get());

    // 1. System module (auth, users, authorization)
    cnetboot::system::detail::declare_auth_handlers(bundle.routes, {
        .edge = std::make_shared<web::edge_options>(),
        .openapi = bundle.openapi,
    });
    cnetboot::system::declare_user_routes(
        bundle.routes,
        [](const cnetmod::http::request_context&)
            -> std::expected<std::unique_ptr<cnetboot::system::user_service>,
                cnetboot::framework::error::error_code> {
            return std::unexpected{cnetboot::framework::error::error_code::upstream_unavailable};
        },
        bundle.openapi);
    cnetboot::system::declare_authorization_routes(bundle.routes, {}, bundle.openapi);

    // 2. AI module (provider & model catalog)
    cnetboot::ai::declare_llm_routes(
        bundle.routes,
        std::make_shared<cnetboot::framework::config::llm_directory>(),
        bundle.openapi);

    // 3. Chat module (sessions & messages)
    cnetboot::chat::declare_chat_routes(
        bundle.routes,
        [](const cnetmod::http::request_context&)
            -> std::expected<std::unique_ptr<cnetboot::chat::chat_service_scope>,
                cnetboot::framework::error::error_code> {
            return std::unexpected{cnetboot::framework::error::error_code::upstream_unavailable};
        },
        bundle.openapi);

    // 4. Tenant module (control plane, declarative webhook CRUD, lifecycle & OIDC/SSO)
    tenant_mod::declare_tenant_control_routes(bundle.routes, {
        .capsules = capsules,
        .api_keys = api_keys,
        .webhooks = std::make_shared<tenant_mod::webhook_dispatcher>(
            tenant_mod::webhook_transport{}),
        .lifecycle = std::make_shared<saas::tenant_lifecycle_coordinator>(),
        .storage = std::make_shared<cnetboot::framework::storage::local_object_storage>(
            std::filesystem::temp_directory_path() / "cnetboot-offline-storage"),
        .workspaces = workspaces,
        .jobs = std::make_shared<saas::async_job_runner>(),
        .openapi = bundle.openapi,
    });

    tenant_mod::declare_oidc_auth_routes(bundle.routes, {
        .workspaces = workspaces,
        .openapi = bundle.openapi,
    });

    // 5. Billing module (checkout, refunds, invoices, webhooks)
    billing_mod::declare_billing_routes(bundle.routes, {
        .capsules = capsules,
        .rails = rails,
        .engine = engine,
        .openapi = bundle.openapi,
    });

    return bundle;
}

[[nodiscard]] auto trim_ascii(std::string_view sv) noexcept -> std::string_view
{
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
        sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
        sv.remove_suffix(1);
    if (sv.size() >= 2 && ((sv.front() == '"' && sv.back() == '"') ||
                           (sv.front() == '\'' && sv.back() == '\'')))
    {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return sv;
}

struct parsed_doctor_config
{
    std::string profile{"dev_memory"};
    std::string jwt_secret;
    std::vector<std::string> cors_allow_origins{"*"};
};

[[nodiscard]] auto inspect_yaml_for_doctor(const std::string& path) -> parsed_doctor_config
{
    parsed_doctor_config cfg;
    if (const auto* env_jwt = std::getenv("CNETBOOT_JWT_SECRET"); env_jwt != nullptr)
        cfg.jwt_secret = env_jwt;
    if (const auto* env_profile = std::getenv("CNETBOOT_PROFILE");
        env_profile != nullptr && *env_profile != '\0')
    {
        cfg.profile = env_profile;
    }

    std::ifstream in{path};
    if (!in)
        return cfg;

    bool in_cors_list = false;
    std::vector<std::string> yaml_origins;
    std::string line;
    while (std::getline(in, line))
    {
        const auto hash = line.find('#');
        const auto clean = trim_ascii(hash == std::string::npos ? std::string_view{line}
                                                                : std::string_view{line}.substr(0, hash));
        if (clean.empty())
            continue;

        if (in_cors_list)
        {
            if (clean.starts_with("- "))
            {
                yaml_origins.emplace_back(trim_ascii(clean.substr(2)));
                continue;
            }
            in_cors_list = false;
        }

        if (clean.starts_with("runtime_profile:"))
        {
            if (std::getenv("CNETBOOT_PROFILE") == nullptr)
                cfg.profile = std::string{trim_ascii(clean.substr(std::string_view{"runtime_profile:"}.size()))};
        }
        else if (clean.starts_with("secret:"))
        {
            const auto val = trim_ascii(clean.substr(std::string_view{"secret:"}.size()));
            if (cfg.jwt_secret.empty() && !val.empty())
                cfg.jwt_secret = std::string{val};
        }
        else if (clean.starts_with("cors_allow_origins:"))
        {
            const auto rest = trim_ascii(clean.substr(std::string_view{"cors_allow_origins:"}.size()));
            if (rest.empty())
                in_cors_list = true;
            else if (rest.starts_with('[') && rest.ends_with(']'))
            {
                auto inner = rest.substr(1, rest.size() - 2);
                while (!inner.empty())
                {
                    const auto comma = inner.find(',');
                    const auto item = trim_ascii(comma == std::string_view::npos ? inner : inner.substr(0, comma));
                    if (!item.empty())
                        yaml_origins.emplace_back(item);
                    if (comma == std::string_view::npos)
                        break;
                    inner.remove_prefix(comma + 1);
                }
            }
        }
    }

    if (!yaml_origins.empty())
        cfg.cors_allow_origins = std::move(yaml_origins);
    return cfg;
}

} // namespace

auto parse_cli(int argc, char** argv) -> cli_invocation
{
    cli_invocation cli;
    int i = 1;
    if (i < argc)
    {
        const std::string_view first{argv[i]};
        if (first == "serve" || first == "doctor" || first == "export-artifacts" ||
            first == "--help" || first == "-h" || first == "help")
        {
            cli.command = (first == "-h" || first == "help") ? "--help" : std::string{first};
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
    }
    return cli;
}

auto run(std::string configuration_file) -> int
{
    auto host = app::application_builder{"cnetboot"}
                    .configuration_file(std::move(configuration_file))
                    .enable_auto_configuration()
                    .add_module<platform_module>()
                    .add_module<tenant_module>()
                    .add_module<billing_module>()
                    .add_module<identity_module>()
                    .add_module<ai_module>()
                    .add_module<chat_module>()
                    .build();
    if (!host)
    {
        logger::critical{"cnetboot: application build failed: {}", host.error().describe()};
        return 1;
    }

    if (const auto served = host->run(); !served)
    {
        logger::critical{"cnetboot: application run failed: {}", served.error().message()};
        return 1;
    }
    return 0;
}

auto run_doctor(const cli_invocation& cli) -> int
{
    auto cfg = inspect_yaml_for_doctor(cli.config_file);
    const std::string profile_text = cli.profile_override.value_or(cfg.profile);
    const auto parsed_profile = health::parse_runtime_profile(profile_text);
    if (!parsed_profile)
    {
        std::println(std::cerr, "cnetboot doctor: {}", parsed_profile.error());
        return 2;
    }

    const auto bundle = build_offline_contract_bundle();
    const auto report = health::run_preflight_checks({
        .profile = *parsed_profile,
        .jwt_secret = cfg.jwt_secret,
        .cors_allow_origins = cfg.cors_allow_origins,
        .durable_saas_store = true,
        .durable_billing_store = true,
        .durable_gas_bank = true,
        .durable_object_storage = true,
        .routes = &bundle.routes,
    });

    if (cli.json_output)
        std::println("{}", cnetmod::json::write_document(report.to_json()).value_or("{}"));
    else
        std::print("{}", report.to_text());
    return report.ok() ? 0 : 1;
}

auto run_export_artifacts(const cli_invocation& cli) -> int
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

    const auto bundle = build_offline_contract_bundle();
    const auto openapi_json = cnetmod::json::write_document(bundle.openapi->build_document()).value_or("{}");
    const auto ts_sdk = web::emit_typescript_sdk(*bundle.openapi);
    const auto catalog = cnetboot::security::extract_permission_catalog(bundle.routes);
    const auto rbac_sql = cnetboot::security::render_permission_seed_sql(catalog);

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
        std::println("  exported {} ({} bytes)", target.string(), content.size());
        return static_cast<bool>(out);
    };

    std::println("cnetBoot offline contract export -> {}", out_dir.string());
    if (!write_text("openapi.json", openapi_json) ||
        !write_text("client.ts", ts_sdk) ||
        !write_text("rbac_seed.sql", rbac_sql))
    {
        return 1;
    }
    std::println("Done ({} RBAC permissions cataloged).", catalog.size());
    return 0;
}

auto dispatch_cli(int argc, char** argv) -> int
{
    const auto cli = parse_cli(argc, argv);
    if (cli.command == "--help")
    {
        print_help();
        return 0;
    }
    if (cli.command == "doctor")
        return run_doctor(cli);
    if (cli.command == "export-artifacts")
        return run_export_artifacts(cli);
    return run(cli.config_file);
}

} // namespace cnetboot::bootstrap
