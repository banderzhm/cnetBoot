module cnetboot.bootstrap.kernel;

import std;
import cnetmod.protocol.http.middleware;
import cnetmod.application;
import cnetmod.json;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.mysql;
import cnetmod.protocol.redis;
import cnetboot.framework.cache.redis_cache;
import cnetboot.framework.audit;
import cnetboot.framework.audit.mysql;
import cnetboot.framework.audit.record;
import cnetboot.framework.concurrency.distributed_lock;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.feature_flags.record;
import cnetboot.framework.health.preflight;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.migration;
import cnetboot.framework.migration.mysql;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.sql_debug;
import cnetboot.framework.tenant;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.redis_stores;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace concurrency = fw::concurrency;
namespace flags = fw::feature_flags;
namespace health = fw::health;
namespace migration = fw::migration;
namespace outbox = fw::outbox;
namespace scheduler = fw::scheduler;
namespace tenant_ctx = fw::tenant;
namespace web = fw::web;
} // namespace

namespace {
[[nodiscard]] auto validate_platform_options(const platform_options& options)
    -> std::expected<void, std::string>
{
    if (options.slow_query_threshold_ms <= 0)
        return std::unexpected{"slow_query_threshold_ms must be positive"};
    if (options.mapper_directory.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected{"mapper_directory must not be empty"};
    if (const auto parsed = health::parse_runtime_profile(options.runtime_profile); !parsed)
        return std::unexpected{parsed.error()};
    return {};
}

[[nodiscard]] auto resolve_effective_profile(std::string_view configured)
    -> health::runtime_profile
{
    if (const auto* env_profile = std::getenv("CNETBOOT_PROFILE");
        env_profile != nullptr && *env_profile != '\0')
    {
        auto parsed = health::parse_runtime_profile(env_profile);
        if (!parsed) throw std::invalid_argument("Invalid CNETBOOT_PROFILE: " + parsed.error());
        return *parsed;
    }
    return health::parse_runtime_profile(configured)
        .value_or(health::runtime_profile::dev_memory);
}

[[nodiscard]] auto load_business_statements(std::string directory)
    -> std::shared_ptr<cnetmod::orm::mapper_registry>
{
    auto registry = std::make_shared<cnetmod::orm::mapper_registry>();
    if (auto loaded = registry->load_directory(directory); !loaded)
        throw std::runtime_error{loaded.error()};
    return registry;
}

} // namespace

auto platform_module::name() const -> std::string_view { return "platform"; }

void platform_module::configure_options(app::options_registry& options)
{
    options.section<diagnostics_options>("diagnostics")
        .reload(app::options_reload::runtime_safe)
        .validate([](const diagnostics_options& settings) -> std::expected<void, std::string> {
            if (settings.slow_job_ms <= 0 || settings.outbox_overdue_ms <= 0)
                return std::unexpected{"diagnostic thresholds must be positive"};
            return {};
        });
    options.section<platform_options>("platform")
        .validate(validate_platform_options);
    if (!kernel_only_)
    {
        options.section<web::edge_options>(std::string{web::edge_section_name})
            .validate(web::validate_edge_options);
        options.section<tenant_ctx::tenant_options>("tenant")
            .validate(tenant_ctx::validate_tenant_options);
    }
    options.section<migration::migration_options>("migration")
        .validate(migration::validate_migration_options);
    options.section<fw::config::mq_options>(std::string{fw::config::mq_section_name})
        .validate(fw::config::validate_mq_options);
}

auto platform_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    const auto options = context.options.current<platform_options>("platform");

    profile_ = resolve_effective_profile(options->runtime_profile);
    const auto* override_profile = std::getenv("CNETBOOT_PROFILE");
    logger::info{"Runtime profile {} from {}", health::to_string(profile_),
        override_profile && *override_profile ? "CNETBOOT_PROFILE" : "platform.runtime_profile"};
    cors_allow_origins_ = options->cors_allow_origins;
    auto_sync_permissions_ = options->auto_sync_permissions;
    jwt_secret_ = context.configuration.security.jwt.secret;

    fw::configure_sql_debug_logging(options->sql_debug_log, options->slow_query_threshold_ms);
    if (const auto threshold = fw::sql_debug_threshold_ms.load())
        logger::info{"SQL debug logging enabled (slow threshold {} ms)", threshold};

    if (starters_)
    {
        if (auto configured = starters_(context); !configured) return configured;
    }
    starters defaults{di};
    di.instance<reload_stats>(std::make_shared<reload_stats>());
    di.singleton<durable_wiring_state>([](app::component_resolver&) {
        return std::make_shared<durable_wiring_state>();
    });
    di.singleton<cnetmod::metrics_collector>([](app::component_resolver&) {
        return std::make_shared<cnetmod::metrics_collector>();
    });
    di.singleton<fw::saas::drain_tracker>([](app::component_resolver&) {
        return std::make_shared<fw::saas::drain_tracker>();
    });
    di.singleton<web::openapi_builder>(
        [title = api_title_, version = api_version_](app::component_resolver&) {
            return std::make_shared<web::openapi_builder>(
                web::openapi_info{.title = title, .version = version});
        });
    if (!kernel_only_)
    {
        di.singleton<cnetmod::orm::mapper_registry>(
            std::string{business_statements},
            [dir = options->mapper_directory](app::component_resolver&) {
                return load_business_statements(dir);
            });
    }

    app::add_repository<fw::audit_log_record>(di, primary_source());
    di.singleton<fw::audit_log_service>([](app::component_resolver& r) {
        return std::make_shared<fw::mysql_audit_log_service>(
            owned_repository<fw::audit_log_record>(r));
    });

    di.singleton<cnetmod::redis::redis_template>(
        std::string{session_cache},
        [](app::component_resolver& r) {
            return std::make_shared<cnetmod::redis::redis_template>(
                r.get<app::redis_service>(std::string{session_cache}).make_template());
        });

    defaults.provide<fw::cache::redis_cache>([](app::component_resolver& r) {
        return std::make_shared<fw::cache::redis_cache>(
            r.shared<cnetmod::redis::redis_template>(std::string{session_cache}));
    });
    defaults.provide<concurrency::lock_store>(
        [](app::component_resolver& r) -> std::shared_ptr<concurrency::lock_store> {
            auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
            return std::make_shared<concurrency::redis_lock_store>(redis);
        });
    defaults.provide<concurrency::distributed_lock_manager>([](app::component_resolver& r) {
        return std::make_shared<concurrency::distributed_lock_manager>(
            r.shared<concurrency::lock_store>());
    });

    defaults.provide<web::distributed_rate_limit_store>(
        [](app::component_resolver& r) -> std::shared_ptr<web::distributed_rate_limit_store> {
            auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
            return std::make_shared<web::redis_rate_limit_store>(redis);
        });
    defaults.provide<web::idempotency_store>(
        [](app::component_resolver& r) -> std::shared_ptr<web::idempotency_store> {
            auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
            return std::make_shared<web::redis_idempotency_store>(redis);
        });

    defaults.provide<migration::migration_executor>(
        [](app::component_resolver& r) -> std::shared_ptr<migration::migration_executor> {
            auto& mysql = r.get<app::mysql_service>(std::string{primary_data_source});
            return std::make_shared<migration::mysql_migration_executor>(mysql);
        });
    const auto mig_options = context.options.current<migration::migration_options>("migration");
    di.singleton<migration::schema_migrator>([opts = *mig_options](app::component_resolver& r) {
        return std::make_shared<migration::schema_migrator>(
            r.get<migration::migration_executor>(), opts);
    });
    di.singleton<startup_migration_state>([](app::component_resolver&) {
        return std::make_shared<startup_migration_state>();
    });

    defaults.provide<outbox::outbox_store>(
        [](app::component_resolver& r) -> std::shared_ptr<outbox::outbox_store> {
            auto& mysql = r.get<app::mysql_service>(std::string{primary_data_source});
            return std::make_shared<outbox::mysql_outbox_store>(mysql);
        });
    defaults.provide<outbox::outbox_relay>([](app::component_resolver& r) {
        return std::make_shared<outbox::outbox_relay>(r.shared<outbox::outbox_store>());
    });

    defaults.provide<scheduler::distributed_job_scheduler>([](app::component_resolver& r) {
        return std::make_shared<scheduler::distributed_job_scheduler>(
            r.shared<concurrency::distributed_lock_manager>());
    });
    defaults.provide<flags::feature_flag_service>([](app::component_resolver&) {
        return std::make_shared<flags::feature_flag_service>();
    });
    app::add_repository<flags::feature_flag_record>(di, primary_source());
    defaults.provide<flags::mysql_feature_flag_loader>([](app::component_resolver& r) {
        return std::make_shared<flags::mysql_feature_flag_loader>(
            owned_repository<flags::feature_flag_record>(r), r.get<flags::feature_flag_service>());
    });
    defaults.provide<health::readiness_aggregator>([](app::component_resolver&) {
        return std::make_shared<health::readiness_aggregator>();
    });
    defaults.provide<web::outbound_http_client>([](app::component_resolver& r) {
        auto& exec = r.get<app::execution_context>();
        return std::make_shared<web::outbound_http_client>(&exec.control_event_loop());
    });
    defaults.provide<fw::mq::message_queue>([](app::component_resolver& r) {
        const auto opts =
            r.get<app::options_monitor<fw::config::mq_options>>(
                fw::config::mq_section_name).current();
        auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
        auto& exec = r.get<app::execution_context>();
        auto mq = fw::mq::make_message_queue(*opts, &redis, &exec.control_event_loop());
        if (!mq)
            throw std::runtime_error{mq.error()};
        logger::info{"cnetboot: async MQ backend={}", (*mq)->backend_name()};
        return std::move(*mq);
    });
    return {};
}

} // namespace cnetboot::bootstrap
