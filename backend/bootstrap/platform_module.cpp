module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.response;
import cnetboot.framework.web.wire;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware;
import cnetmod.protocol.mysql;
import cnetmod.protocol.redis;
import cnetboot.framework.audit;
import cnetboot.framework.audit.mysql;
import cnetboot.framework.audit.record;
import cnetboot.framework.concurrency.distributed_lock;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.error;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.health.preflight;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.migration;
import cnetboot.framework.migration.mysql;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.sql_debug;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.redis_stores;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.trace_debug;
import cnetboot.framework.web.ts_sdk_emitter;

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

constexpr std::size_t request_body_limit{1024 * 1024};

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
    defaults.provide<flags::mysql_feature_flag_loader>([](app::component_resolver& r) {
        auto& mysql = r.get<app::mysql_service>(std::string{primary_data_source});
        return std::make_shared<flags::mysql_feature_flag_loader>(
            mysql, r.get<flags::feature_flag_service>());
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

static void register_openapi(cnetmod::http::router& routes, const std::shared_ptr<web::openapi_builder>& openapi)
{
    web::api_router api{routes, openapi};
    api.raw_get({
            .path = "/openapi.json",
            .summary = "Export OpenAPI 3.1 specification",
            .operation_id = "getOpenApiSpec",
            .tag = "platform",
            .is_anonymous = true,
        },
        [spec = openapi](cnetmod::http::request_context& req)
            -> cnetmod::task<void>
        {
            web::respond_document(req, spec->build_document());
            co_return;
        });
}

void platform_module::declare_offline_contract(const offline_contract_context& context) const
{
    if (!kernel_only_) register_openapi(context.routes, context.openapi);
}

auto platform_module::compose(app::composition_context& context)
    -> std::expected<void, std::string>
{
    routes_ = &context.routes;
    auto& di = context.components;

    std::shared_ptr<const web::edge_options> edge;
    std::shared_ptr<const tenant_ctx::tenant_options> tenant;
    if (!kernel_only_)
    {
        edge = di.get<app::options_monitor<web::edge_options>>(web::edge_section_name).current();
        tenant = di.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();
    }
    const auto platform = di.get<app::options_monitor<platform_options>>("platform").current();

    auto rl_store = di.shared<web::distributed_rate_limit_store>();
    auto idem_store = di.shared<web::idempotency_store>();
    auto readiness = di.shared<health::readiness_aggregator>();
    auto outbox_store = di.shared<outbox::outbox_store>();
    auto outbox_relay = di.shared<outbox::outbox_relay>();
    auto redis = di.shared<cnetmod::redis::redis_template>(std::string{session_cache});
    auto metrics = di.shared<cnetmod::metrics_collector>();
    auto drain = di.shared<fw::saas::drain_tracker>();
    auto outbound_http = di.shared<web::outbound_http_client>();
    auto openapi = di.shared<web::openapi_builder>();

    mysql_ = di.shared<app::mysql_service>(std::string{primary_data_source});
    migrator_ = di.shared<migration::schema_migrator>();
    migration_state_ = di.shared<startup_migration_state>();
    wiring_state_ = di.shared<durable_wiring_state>();
    auto scheduler_ = di.shared<scheduler::distributed_job_scheduler>();
    flag_loader_ = di.shared<flags::mysql_feature_flag_loader>();
    mq_ = di.shared<fw::mq::message_queue>();
    mq_options_ = *di.get<app::options_monitor<fw::config::mq_options>>(
        fw::config::mq_section_name).current();

    if (!kernel_only_)
    {
        if (auto reg = scheduler_->register_job({
                .name = "outbox-relay",
                .interval = std::chrono::milliseconds{2000},
                .lock_ttl = std::chrono::milliseconds{15000},
                .run_immediately = true,
                .guarded_handler = [relay = outbox_relay](scheduler::job_context job) -> cnetmod::task<std::expected<void, std::string>>
                {
                    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    const auto rep = co_await relay->poll_once(now_ms, job.cancellation);
                    if (!rep)
                        co_return std::unexpected{rep.error()};
                    co_return {};
                },
            });
            !reg)
        {
            return std::unexpected{reg.error()};
        }
    }

    readiness->add_check(
        "scheduler", false,
        [sched = scheduler_]() -> cnetmod::task<health::probe_check_result>
        {
            if (!sched || !sched->is_started())
            {
                co_return health::probe_check_result{
                    .healthy = true,
                    .detail = "scheduler idle",
                };
            }
            if (!sched->has_stalled_jobs())
            {
                co_return health::probe_check_result{
                    .healthy = true,
                    .detail = "all scheduled jobs active",
                };
            }
            std::string stalled_names;
            for (const auto& st : sched->stats())
            {
                if (st.stalled)
                {
                    if (!stalled_names.empty())
                        stalled_names += ", ";
                    stalled_names += st.name;
                }
            }
            co_return health::probe_check_result{
                .healthy = false,
                .detail = std::format("stalled job(s): {}", stalled_names),
            };
        });

    readiness->add_check(
        "mysql", true,
        [mysql = mysql_]() -> cnetmod::task<health::probe_check_result>
        {
            auto conn = co_await mysql->acquire();
            if (!conn)
                co_return health::probe_check_result{.healthy = false, .detail = conn.error().message()};
            const auto ping = co_await (*conn)->ping();
            co_return health::probe_check_result{
                .healthy = ping.ok(),
                .detail = ping.ok() ? "ok" : ping.error_msg,
            };
        });
    readiness->add_check(
        "migrations", true,
        [state = migration_state_]() -> cnetmod::task<health::probe_check_result>
        {
            const bool done = state->completed.load(std::memory_order_acquire);
            const auto ver = state->current_version.load(std::memory_order_acquire);
            co_return health::probe_check_result{
                .healthy = done,
                .detail = done ? std::format("v{}", ver) : std::string{"pending"},
            };
        });
    readiness->add_check(
        "redis", true,
        [redis]() -> cnetmod::task<health::probe_check_result>
        {
            const auto pong = co_await redis->get("cnetboot:health:probe");
            co_return health::probe_check_result{
                .healthy = pong.has_value(),
                .detail = pong ? "ok" : pong.error().message(),
            };
        });
    if (!kernel_only_)
    {
        readiness->add_check(
            "outbox_dlq", false,
            [store = outbox_store]() -> cnetmod::task<health::probe_check_result>
            {
                const auto dlq = co_await store->count_by_status(outbox::outbox_status::dead_letter);
                if (!dlq)
                    co_return health::probe_check_result{.healthy = false, .detail = dlq.error()};
                co_return health::probe_check_result{
                    .healthy = (*dlq == 0U),
                    .detail = std::format("dead_letter={}", *dlq),
                };
            });
    }

    std::shared_ptr<web::wire::bindings> rpc_bindings;
    if (web::wire::enabled())
    {
        const auto* reflection = std::getenv("CNETBOOT_GRPC_REFLECTION");
        rpc_bindings = web::wire::install_runtime(context.routes,
            [drain] { return !drain || !drain->draining(); },
            reflection && std::string_view{reflection} == "1");
    }

    context.routes.get(
        "/metrics",
        [metrics, drain, outbound_http, rpc_bindings, wiring = wiring_state_, jobs = scheduler_,
            diagnostics = di.shared<app::options_monitor<diagnostics_options>>("diagnostics"),
            reload = di.shared<reload_stats>(),
            queue = kernel_only_ ? nullptr : outbox_store](cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto settings = diagnostics->current();
            std::string body = metrics->serialize();
            body += std::format("cnetboot_config_applied_total {}\ncnetboot_config_rejected_total {}\n"
                "cnetboot_config_restart_required {}\ncnetboot_slow_job_threshold_ms {}\n"
                "cnetboot_outbox_overdue_threshold_ms {}\n",
                reload->applied.load(), reload->rejected.load(), int(reload->restart_required.load()),
                settings->slow_job_ms, settings->outbox_overdue_ms);
            body += std::format("cnetboot_sql_debug_threshold_ms {}\n", fw::sql_debug_threshold_ms.load());
            if (wiring && wiring->billing_metrics) body += wiring->billing_metrics();
            if (jobs)
                for (const auto& job : jobs->stats())
                    body += std::format("cnetboot_job_runs_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_failures_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_lock_skips_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_lease_losses_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_stalled{{name=\"{}\"}} {}\n"
                        "cnetboot_job_last_duration_ms{{name=\"{}\"}} {}\n",
                        job.name, job.runs, job.name, job.failures, job.name, job.skipped_locked,
                        job.name, job.lease_losses, job.name, int(job.stalled), job.name, job.last_duration_ms);
            if (queue)
            {
                auto report = co_await queue->backlog(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
                body += std::format("cnetboot_outbox_probe_ok {}\n", report ? 1 : 0);
                if (report)
                    body += std::format("cnetboot_outbox_pending {}\ncnetboot_outbox_processing {}\n"
                        "cnetboot_outbox_dead_letters {}\ncnetboot_outbox_overdue_ms {}\n",
                        report->pending, report->processing, report->dead_letters, report->overdue_ms);
            }
            if (rpc_bindings) body += web::wire::prometheus(*rpc_bindings);
            body += health::render_runtime_prometheus_metrics({
                .in_flight_requests = drain ? drain->in_flight() : 0U,
                .draining = drain ? drain->draining() : false,
                .outbound_idle_connections =
                    outbound_http ? outbound_http->idle_connections() : 0U,
            });
            req.resp()
                .set_status(cnetmod::http::status::ok)
                .set_header("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
                .set_body(std::move(body));
            co_return;
        },
        web::anonymous());
    context.routes.get("/health/live", health::liveness_handler(), web::anonymous());
    context.routes.get("/health/ready", health::readiness_handler(readiness), web::anonymous());

    if (!kernel_only_)
    {
        register_openapi(context.routes, openapi);
        context.routes.get(
            "/openapi/client.ts",
            [openapi](cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                req.text(cnetmod::http::status::ok, web::emit_typescript_sdk(*openapi));
                req.resp().set_header("Content-Type", "text/typescript; charset=utf-8");
                co_return;
            },
            web::anonymous());

        context.routes.get(
            "/docs",
            [openapi](cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                req.text(cnetmod::http::status::ok,
                         web::render_docs_html(openapi->info().title, "/openapi.json"));
                req.resp().set_header("Content-Type", "text/html; charset=utf-8");
                co_return;
            },
            web::anonymous());

        context.routes.on_unmatched(
            [](cnetmod::http::request_context& req,
               const cnetmod::http::unmatched_request& unmatched) -> cnetmod::task<void>
            {
                const auto code = unmatched.status == cnetmod::http::status::method_not_allowed
                    ? fw::error::error_code::request_method_not_allowed
                    : fw::error::error_code::request_not_found;
                web::respond_error(req, code);
                co_return;
            });
    }

    const auto* trace_debug_env = std::getenv("CNETBOOT_TRACE_DEBUG");
    const bool trace_debug_enabled = platform->trace_debug_log ||
        (trace_debug_env != nullptr && std::string_view{trace_debug_env} == "1");

    // Native cnetmod production edge & observability pipeline (outer -> inner):
    // recover -> request_id -> W3C tracing -> Prometheus metrics -> access_log -> CORS
    if (web::wire::enabled())
        context.middleware.push_back(web::wire::adapt_errors());
    context.middleware.push_back(cnetmod::recover());
    context.middleware.push_back(cnetmod::request_id());
    if (auto trace_mw = cnetmod::http::tracing::tracing_middleware({
            .emit_response_traceparent = true,
            .on_end = [](const cnetmod::http::tracing::completed_span& span) {
                const auto us =
                    std::chrono::duration_cast<std::chrono::microseconds>(span.elapsed).count();
                logger::debug{"trace_id={} span_id={} {} {} status={} elapsed_us={}",
                              span.context.trace_id, span.context.span_id,
                              span.method, span.path, span.status_code, us};
            },
        }))
    {
        context.middleware.push_back(std::move(trace_mw));
    }
    context.middleware.push_back(cnetmod::metrics_middleware(*metrics));
    context.middleware.push_back(cnetmod::access_log({
        .lv = logger::level::info,
        .format = trace_debug_enabled ? cnetmod::access_log_format::http
                                      : cnetmod::access_log_format::brief,
        .dump = trace_debug_enabled ? cnetmod::access_log_dump::always
                                    : cnetmod::access_log_dump::error_only,
        .log_request_body = false,
        .log_response_body = false,
        .redact_sensitive_headers = true,
    }));
    context.middleware.push_back(cnetmod::cors({
        .allow_origins = cors_allow_origins_,
        .allow_methods = {"GET", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"},
        .allow_headers = {"Content-Type", "Authorization", "X-API-Key",
                          "X-Tenant-Id", "Idempotency-Key", "X-Request-ID",
                          "traceparent"},
        .expose_headers = {"X-Request-ID", "traceparent"},
    }));

    // Application SaaS & security pipeline:
    context.middleware.push_back(
        [drain](cnetmod::http::request_context& req,
                cnetmod::http::next_fn next) -> cnetmod::task<void>
        {
            auto entered = drain->try_enter();
            if (!entered)
            {
                req.resp()
                    .set_status(cnetmod::http::status::service_unavailable)
                    .set_header("Connection", "close")
                    .set_body(std::string_view{"{\"error\":\"server_draining\"}"});
                co_return;
            }
            co_await next();
        });
    if (!kernel_only_ && tenant)
        context.middleware.push_back(tenant_ctx::tenant_middleware(*tenant));
    context.middleware.push_back(web::trace_debug_middleware(trace_debug_enabled));
    if (!kernel_only_ && edge)
    {
        context.middleware.push_back(web::distributed_rate_limit_middleware(*edge, rl_store));
        context.middleware.push_back(web::idempotency_middleware(
            idem_store, web::idempotency_options{.trusted_proxies = edge->trusted_proxies}));
    }
    // body() drains queued chunks, so streaming routes must enforce the
    // transport cap without inspecting a prefix that belongs to the decoder.
    context.middleware.push_back([limit = cnetmod::body_limit(request_body_limit)]
        (cnetmod::http::request_context& req, cnetmod::http::next_fn next) -> cnetmod::task<void> {
        if (auto stream = req.share_body_stream())
        {
            stream->constrain_limit(request_body_limit);
            if (stream->error()) { req.resp().set_status(413); co_return; }
            co_await next();
        }
        else co_await limit(req, std::move(next));
    });
    return {};
}

auto platform_module::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    if (!kernel_only_)
    {
        // 1. Fail-closed boot-time Preflight Built-In Test (BIT)
        const auto preflight = health::run_preflight_checks({
            .profile = profile_,
            .jwt_secret = jwt_secret_,
            .cors_allow_origins = cors_allow_origins_,
            .durable_saas_store =
                wiring_state_ && wiring_state_->durable_saas_store.load(std::memory_order_acquire),
            .durable_billing_store =
                wiring_state_ && wiring_state_->durable_billing_store.load(std::memory_order_acquire),
            .durable_gas_bank =
                wiring_state_ && wiring_state_->durable_gas_bank.load(std::memory_order_acquire),
            .durable_object_storage =
                wiring_state_ && wiring_state_->durable_object_storage.load(std::memory_order_acquire),
            .routes = routes_,
        });
        if (!preflight.ok())
        {
            logger::critical{"cnetboot: preflight check failed:\n{}", preflight.to_text()};
            co_return std::unexpected{std::make_error_code(std::errc::operation_not_permitted)};
        }
        logger::info{"cnetboot: preflight BIT passed (profile={}, checks={})",
                     health::to_string(profile_), preflight.items.size()};
    }

    // 2. Schema migrations
    if (migrator_)
    {
        const auto migrated = co_await migrator_->migrate();
        if (!migrated)
        {
            logger::critical{"cnetboot: schema migration failed: {}", migrated.error()};
            co_return std::unexpected{std::make_error_code(std::errc::io_error)};
        }
        if (!kernel_only_ && mysql_)
        {
            static constexpr const char* probes[] = {
#include "model_probes.inc"
            };
            auto conn = co_await mysql_->acquire();
            if (!conn) co_return std::unexpected(conn.error());
            for (auto sql : probes)
            {
                const auto checked = co_await (*conn)->execute(sql);
                if (!checked.ok())
                {
                    logger::critical{"ORM schema validation failed: {} ({})", checked.error_msg, sql};
                    co_return std::unexpected(std::make_error_code(std::errc::invalid_argument));
                }
            }
            logger::info{"Validated {} ORM projections", std::size(probes)};
        }
        if (migration_state_)
        {
            migration_state_->current_version.store(migrated->current_version,
                                                    std::memory_order_release);
            migration_state_->completed.store(true, std::memory_order_release);
        }
        logger::info{"cnetboot: schema migrations ready (v{}, applied={}, skipped={})",
                     migrated->current_version, migrated->newly_applied,
                     migrated->already_applied};
    }

    if (kernel_only_)
    {
        logger::info{"cnetboot: kernel host ready (profile={})",
                     health::to_string(profile_)};
        co_return std::expected<void, std::error_code>{};
    }

    // 3. Idempotent RBAC permission catalog sync into sys_menu
    if (auto_sync_permissions_ && routes_ != nullptr && mysql_ != nullptr)
    {
        const auto synced = co_await cnetboot::security::sync_permissions(
            *routes_,
            [mysql = mysql_](const cnetboot::security::permission_descriptor& perm)
                -> cnetmod::task<std::expected<void, std::string>>
            {
                auto conn = co_await mysql->acquire();
                if (!conn)
                    co_return std::unexpected{conn.error().message()};
                const auto res = co_await (*conn)->execute(
                    cnetmod::mysql::with_params(
                        "INSERT IGNORE INTO sys_menu "
                        "(parent_id, menu_name, menu_type, permission, status, visible, route_permission) "
                        "SELECT 0, LEFT({}, 64), 'F', {}, 0, 1, {} FROM DUAL "
                        "WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = {})",
                        {cnetmod::mysql::param_value::from_string(perm.code),
                         cnetmod::mysql::param_value::from_string(perm.code),
                         cnetmod::mysql::param_value::from_string(perm.code),
                         cnetmod::mysql::param_value::from_string(perm.code)}));
                if (!res.ok())
                    co_return std::unexpected{res.error_msg};
                co_return {};
            });
        if (synced)
            logger::info{"cnetboot: synced {} route RBAC permission(s) into sys_menu", *synced};
        else
            logger::warn{"cnetboot: RBAC permission sync skipped: {}", synced.error()};
    }

    // 4. Runtime feature flags background sync
    if (flag_loader_)
    {
        if (const auto loaded = co_await flag_loader_->sync_once())
            logger::info{"cnetboot: loaded {} runtime feature flag(s)", *loaded};
        else
            logger::warn{"cnetboot: initial feature flag sync skipped: {}", loaded.error()};

        auto loader = flag_loader_;
        auto& exec = runtime.executor();
        const auto spawned = runtime.spawn_managed(
            "cnetboot-feature-flags-sync",
            [loader, &exec](cnetmod::cancel_token& token)
                -> cnetmod::task<std::expected<void, std::error_code>>
            {
                while (!token.is_cancelled())
                {
                    if (!co_await exec.sleep(std::chrono::seconds{30}, token))
                        break;
                    if (const auto synced = co_await loader->sync_once(); !synced)
                    {
                        logger::warn{
                            "cnetboot: feature flag sync failed (retaining last snapshot): {}",
                            synced.error()};
                    }
                }
                co_return std::expected<void, std::error_code>{};
            });
        if (!spawned)
        {
            logger::error{"cnetboot: failed to start feature-flags-sync task: {}",
                spawned.error().message()};
            co_return std::unexpected{spawned.error()};
        }
    }

    co_return std::expected<void, std::error_code>{};
}

// Start periodic work only after all business modules have hydrated their state.
auto host_finalizer::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    // Start unified distributed periodic job scheduler for ALL registered jobs
    // (outbox-relay, billing-maintenance, multipart-gc, and any third-party jobs).
    if (scheduler_)
    {
        auto& exec = runtime.executor();
        const auto started = scheduler_->start_all(
            [&runtime](std::string task_name,
                std::function<cnetmod::task<std::expected<void, std::error_code>>(cnetmod::cancel_token&)> fn)
            {
                return runtime.spawn_managed(std::move(task_name), std::move(fn));
            },
            [&exec](std::chrono::milliseconds delay, cnetmod::cancel_token& token)
                -> cnetmod::task<bool>
            {
                co_return (co_await exec.sleep(delay, token)).has_value();
            });
        if (!started)
        {
            logger::error{"cnetboot: failed to start distributed job scheduler: {}",
                started.error().message()};
            co_return std::unexpected{started.error()};
        }
        logger::info{"cnetboot: started {} scheduled background job(s)", *started};
    }

    co_return std::expected<void, std::error_code>{};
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
        .capsules = std::make_shared<fw::saas::tenant_capsule_store>(),
        .workspaces = std::make_shared<fw::saas::workspace_directory>(),
    };
    for (const auto& mod : catalog)
        mod->declare_offline_contract(ctx);
    if (options.native) options.native->describe(ctx);
    return bundle;
}

void register_modules(app::application_builder& builder, std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options)
{
    for (const auto& mod : catalog) builder.add_module(mod);
    if (options.native) options.native->install(builder);

    auto finalizer = std::make_shared<host_finalizer>();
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
}

namespace {

// The native snapshot includes validated restart-only sections even though
// their consumers still use the startup values. Track that difference across
// unrelated reloads, including extensions with their own reload policies.
class restart_tracker
{
    decltype(app::application_configuration::sections) initial_;
    std::set<std::string> pending_;

public:
    explicit restart_tracker(app::application_configuration config)
        : initial_{std::move(config.sections)} {}

    bool update(app::configuration_reload_result& result,
        app::application_host& host)
    {
        if (result.changed_sections.empty())
            return result.restart_required || !pending_.empty();
        auto current = host.configuration();
        for (const auto& name : result.changed_sections)
        {
            if (std::ranges::contains(result.changed, name)) continue;
            auto before = initial_.find(name);
            auto after = current.sections.find(name);
            bool same = before == initial_.end() ? after == current.sections.end() :
                after != current.sections.end() && cnetmod::json::equivalent(before->second, after->second);
            if (name == "platform")
            {
                // Only the SQL controls can change while the platform is live.
                auto decode = [](const auto& sections) -> std::optional<platform_options> {
                    auto found = sections.find("platform");
                    if (found == sections.end()) return platform_options{};
                    auto value = cnetmod::json::from_document_with_defaults<platform_options>(found->second);
                    if (!value) return std::nullopt;
                    return std::move(*value);
                };
                auto original = decode(initial_);
                const auto next = decode(current.sections);
                if (!original || !next)
                {
                    pending_.insert(name);
                    logger::warn{"Cannot decode platform settings for SQL logging"};
                    continue;
                }
                if (fw::configure_sql_debug_logging(next->sql_debug_log, next->slow_query_threshold_ms))
                    result.applied = true;
                original->sql_debug_log = next->sql_debug_log;
                original->slow_query_threshold_ms = next->slow_query_threshold_ms;
                same = original == next;
            }
            if (same) pending_.erase(name);
            else pending_.insert(name);
        }
        return result.framework_restart_required || !pending_.empty();
    }
};

} // namespace

auto run_catalog(std::string configuration_file, std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options) -> int
{
    auto builder = app::application_builder{options.app_name}
                       .configuration_file(configuration_file)
                       .enable_auto_configuration();
    register_modules(builder, std::move(catalog), options);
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
        watcher = std::jthread([&host, stats, watch_config, file = std::filesystem::path{configuration_file},
            stamp, restart = restart_tracker{host->configuration()}]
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
                    auto result = host->reload_configuration();
                    if (!result)
                    {
                        ++stats->rejected;
                        logger::warn{"Configuration reload rejected"};
                        continue;
                    }
                    const bool pending = restart.update(*result, *host);
                    stats->restart_required.store(pending);
                    if (result->applied)
                    {
                        ++stats->applied;
                        logger::info{"Applied runtime-safe configuration changes"};
                    }
                    if (pending)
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

} // namespace cnetboot::bootstrap
