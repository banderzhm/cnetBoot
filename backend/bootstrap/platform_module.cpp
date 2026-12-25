
module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware;
import cnetmod.protocol.mysql;
import cnetmod.protocol.redis;
import cnetboot.chat.mapper.chat_mapper;
import cnetboot.framework.audit;
import cnetboot.framework.audit.mysql;
import cnetboot.framework.audit.record;
import cnetboot.framework.concurrency.distributed_lock;
import cnetboot.framework.error;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.migration;
import cnetboot.framework.migration.mysql;
import cnetboot.framework.outbox;
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.realtime_hub;
import cnetboot.framework.saas.redis_gas_bank;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.billing.controller.billing_routes;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.controller.api_key_auth_middleware;
import cnetboot.tenant.controller.oidc_auth_routes;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.ts_sdk_emitter;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.sql_debug;
import cnetboot.framework.web.trace_debug;

namespace cnetboot::bootstrap {
namespace {


constexpr std::size_t request_body_limit{1024 * 1024};

/**
 * @brief Loads and validates the chat XML statement set.
 *
 * load_directory() loads every XML file in the directory, and CMake copies
 * ChartMapper.xml, ChatMapper.xml and ReadingCacheMapper.xml into the same
 * `mapper/` folder, so all three validation contracts apply to one registry
 * and the three mapper families observe exactly the same statement set.
 */
[[nodiscard]] auto validate_platform_options(const platform_options &options)
    -> std::expected<void, std::string> {
  if (options.mapper_directory.find_first_not_of(" \t\r\n") ==
      std::string::npos)
    return std::unexpected{"mapper_directory must not be empty"};
  return {};
}

[[nodiscard]] auto load_business_statements(std::string directory)
    -> std::shared_ptr<cnetmod::orm::mapper_registry> {
  auto registry = std::make_shared<cnetmod::orm::mapper_registry>();
  if (auto loaded = registry->load_directory(directory); !loaded)
    throw std::runtime_error{loaded.error()};
  if (auto valid = cnetboot::chat::validate_chat_mapper_registry(*registry);
      !valid)
    throw std::runtime_error{valid.error()};
  return registry;
}

} // namespace

auto platform_module::name() const -> std::string_view { return "platform"; }

void platform_module::configure_options(
    cnetmod::application::options_registry &options) {
  options.section<platform_options>("platform")
      .validate(validate_platform_options);
  options
      .section<cnetboot::framework::web::edge_options>(
          std::string{cnetboot::framework::web::edge_section_name})
      .validate(cnetboot::framework::web::validate_edge_options);
  options
      .section<cnetboot::framework::migration::migration_options>("migration")
      .validate(cnetboot::framework::migration::validate_migration_options);
  options
      .section<cnetboot::framework::tenant::tenant_options>("tenant")
      .validate(cnetboot::framework::tenant::validate_tenant_options);
}

auto platform_module::register_components(
    cnetmod::application::registration_context &context)
    -> std::expected<void, std::string> {
  const auto options = context.options.current<platform_options>("platform");
  const auto *sql_debug_env = std::getenv("CNETBOOT_SQL_DEBUG");
  const bool sql_debug_enabled = options->sql_debug_log ||
      (sql_debug_env != nullptr && std::string_view{sql_debug_env} == "1");
  cnetboot::framework::configure_sql_debug_logging(
      sql_debug_enabled, options->slow_query_threshold_ms);
  if (sql_debug_enabled)
  {
    logger::info{"cnetboot: SQL debug console logging enabled (slow_threshold={}ms)",
                 options->slow_query_threshold_ms};
  }
  context.components.singleton<cnetmod::metrics_collector>(
      [](cnetmod::application::component_resolver &) {
        return std::make_shared<cnetmod::metrics_collector>();
      });
  context.components.singleton<cnetboot::framework::web::openapi_builder>(
      [](cnetmod::application::component_resolver &) {
        return std::make_shared<cnetboot::framework::web::openapi_builder>(
            cnetboot::framework::web::openapi_info{
                .title = "cnetBoot SaaS API",
                .version = "1.0.0",
            });
      });
  context.components.singleton<cnetmod::orm::mapper_registry>(
      std::string{business_statements},
      [directory = options->mapper_directory](
          cnetmod::application::component_resolver &) {
        return load_business_statements(directory);
      });
  cnetmod::application::add_repository<cnetboot::framework::audit_log_record>(
      context.components, primary_source());
  context.components.singleton<cnetboot::framework::audit_log_service>(
      [](cnetmod::application::component_resolver &resolver) {
        return std::make_shared<cnetboot::framework::mysql_audit_log_service>(
            owned_repository<cnetboot::framework::audit_log_record>(resolver));
      });

  context.components.singleton<cnetboot::framework::concurrency::lock_store>(
      [](cnetmod::application::component_resolver &resolver)
          -> std::shared_ptr<cnetboot::framework::concurrency::lock_store> {
        auto &redis = resolver.get<cnetmod::redis::redis_template>(
            std::string{session_cache});
        return std::make_shared<
            cnetboot::framework::concurrency::redis_lock_store>(redis);
      });
  context.components
      .singleton<cnetboot::framework::concurrency::distributed_lock_manager>(
          [](cnetmod::application::component_resolver &resolver) {
            return std::make_shared<
                cnetboot::framework::concurrency::distributed_lock_manager>(
                resolver.shared<
                    cnetboot::framework::concurrency::lock_store>());
          });
  context.components
      .singleton<cnetboot::framework::web::distributed_rate_limit_store>(
          [](cnetmod::application::component_resolver &resolver)
              -> std::shared_ptr<
                  cnetboot::framework::web::distributed_rate_limit_store> {
            auto &redis = resolver.get<cnetmod::redis::redis_template>(
                std::string{session_cache});
            return std::make_shared<
                cnetboot::framework::web::redis_rate_limit_store>(redis);
          });
  context.components.singleton<cnetboot::framework::web::idempotency_store>(
      [](cnetmod::application::component_resolver &resolver)
          -> std::shared_ptr<cnetboot::framework::web::idempotency_store> {
        auto &redis = resolver.get<cnetmod::redis::redis_template>(
            std::string{session_cache});
        return std::make_shared<
            cnetboot::framework::web::redis_idempotency_store>(redis);
      });
  context.components
      .singleton<cnetboot::framework::migration::migration_executor>(
          [](cnetmod::application::component_resolver &resolver)
              -> std::shared_ptr<
                  cnetboot::framework::migration::migration_executor> {
            auto &mysql = resolver.get<cnetmod::application::mysql_service>(
                std::string{primary_data_source});
            return std::make_shared<
                cnetboot::framework::migration::mysql_migration_executor>(
                mysql);
          });
  const auto mig_options =
      context.options.current<cnetboot::framework::migration::migration_options>(
          "migration");
  context.components.singleton<cnetboot::framework::migration::schema_migrator>(
      [opts = *mig_options](cnetmod::application::component_resolver &resolver) {
        auto &executor =
            resolver.get<cnetboot::framework::migration::migration_executor>();
        return std::make_shared<
            cnetboot::framework::migration::schema_migrator>(executor, opts);
      });
  context.components.singleton<startup_migration_state>(
      [](cnetmod::application::component_resolver &) {
        return std::make_shared<startup_migration_state>();
      });
  context.components.singleton<cnetboot::framework::outbox::outbox_store>(
      [](cnetmod::application::component_resolver &resolver)
          -> std::shared_ptr<cnetboot::framework::outbox::outbox_store> {
        auto &mysql = resolver.get<cnetmod::application::mysql_service>(
            std::string{primary_data_source});
        return std::make_shared<
            cnetboot::framework::outbox::mysql_outbox_store>(mysql);
      });
  context.components.singleton<cnetboot::framework::outbox::outbox_relay>(
      [](cnetmod::application::component_resolver &resolver) {
        return std::make_shared<cnetboot::framework::outbox::outbox_relay>(
            resolver.shared<cnetboot::framework::outbox::outbox_store>());
      });
  context.components
      .singleton<cnetboot::framework::scheduler::distributed_job_scheduler>(
          [](cnetmod::application::component_resolver &resolver) {
            return std::make_shared<
                cnetboot::framework::scheduler::distributed_job_scheduler>(
                resolver.shared<cnetboot::framework::concurrency::
                                        distributed_lock_manager>());
          });
  context.components
      .singleton<cnetboot::framework::feature_flags::feature_flag_service>(
          [](cnetmod::application::component_resolver &) {
            return std::make_shared<
                cnetboot::framework::feature_flags::feature_flag_service>();
          });
  context.components
      .singleton<cnetboot::framework::feature_flags::mysql_feature_flag_loader>(
          [](cnetmod::application::component_resolver &resolver) {
            auto &mysql = resolver.get<cnetmod::application::mysql_service>(
                std::string{primary_data_source});
            auto &flags = resolver.get<
                cnetboot::framework::feature_flags::feature_flag_service>();
            return std::make_shared<
                cnetboot::framework::feature_flags::mysql_feature_flag_loader>(
                mysql, flags);
          });
  context.components
      .singleton<cnetboot::framework::health::readiness_aggregator>(
          [](cnetmod::application::component_resolver &) {
            return std::make_shared<
                cnetboot::framework::health::readiness_aggregator>();
          });
  return {};
}

auto platform_module::compose(
    cnetmod::application::composition_context &context)
    -> std::expected<void, std::string> {
  const auto edge = context.components
                        .get<cnetmod::application::options_monitor<
                            cnetboot::framework::web::edge_options>>(
                            cnetboot::framework::web::edge_section_name)
                        .current();
  const auto tenant = context.components
                          .get<cnetmod::application::options_monitor<
                              cnetboot::framework::tenant::tenant_options>>(
                              "tenant")
                          .current();

  auto rl_store = context.components.shared<
      cnetboot::framework::web::distributed_rate_limit_store>();
  auto idem_store =
      context.components
          .shared<cnetboot::framework::web::idempotency_store>();
  auto readiness = context.components.shared<
      cnetboot::framework::health::readiness_aggregator>();
  auto outbox_store =
      context.components.shared<cnetboot::framework::outbox::outbox_store>();
  auto outbox_relay =
      context.components.shared<cnetboot::framework::outbox::outbox_relay>();
  auto mysql = context.components.shared<cnetmod::application::mysql_service>(
      std::string{primary_data_source});
  auto redis = context.components.shared<cnetmod::redis::redis_template>(
      std::string{session_cache});

  migrator_ = context.components
                  .shared<cnetboot::framework::migration::schema_migrator>();
  migration_state_ = context.components.shared<startup_migration_state>();
  scheduler_ =
      context.components
          .shared<cnetboot::framework::scheduler::distributed_job_scheduler>();
  flag_loader_ =
      context.components
          .shared<cnetboot::framework::feature_flags::mysql_feature_flag_loader>();

  if (auto reg = scheduler_->register_job({
          .name = "outbox-relay",
          .interval = std::chrono::milliseconds{2000},
          .lock_ttl = std::chrono::milliseconds{15000},
          .handler = [relay = outbox_relay]()
              -> cnetmod::task<std::expected<void, std::string>> {
            const auto now_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count();
            const auto rep = co_await relay->poll_once(now_ms);
            if (!rep)
              co_return std::unexpected{rep.error()};
            co_return {};
          },
      });
      !reg) {
    return std::unexpected{reg.error()};
  }

  readiness->add_check(
      "mysql", true,
      [mysql]() -> cnetmod::task<cnetboot::framework::health::probe_check_result> {
        auto conn = co_await mysql->acquire();
        if (!conn)
          co_return cnetboot::framework::health::probe_check_result{
              .healthy = false, .detail = conn.error().message()};
        const auto ping = co_await (*conn)->ping();
        co_return cnetboot::framework::health::probe_check_result{
            .healthy = ping.ok(),
            .detail = ping.ok() ? "ok" : ping.error_msg};
      });
  readiness->add_check(
      "migrations", true,
      [state = migration_state_]()
          -> cnetmod::task<cnetboot::framework::health::probe_check_result> {
        const bool done = state->completed.load(std::memory_order_acquire);
        const auto ver = state->current_version.load(std::memory_order_acquire);
        co_return cnetboot::framework::health::probe_check_result{
            .healthy = done,
            .detail = done ? std::format("v{}", ver) : std::string{"pending"}};
      });
  readiness->add_check(
      "redis", true,
      [redis]() -> cnetmod::task<cnetboot::framework::health::probe_check_result> {
        const auto pong = co_await redis->get("cnetboot:health:probe");
        co_return cnetboot::framework::health::probe_check_result{
            .healthy = pong.has_value(),
            .detail = pong ? "ok" : pong.error().message()};
      });
  readiness->add_check(
      "outbox_dlq", false,
      [store = outbox_store]()
          -> cnetmod::task<cnetboot::framework::health::probe_check_result> {
        const auto dlq = co_await store->count_by_status(
            cnetboot::framework::outbox::outbox_status::dead_letter);
        if (!dlq)
          co_return cnetboot::framework::health::probe_check_result{
              .healthy = false, .detail = dlq.error()};
        co_return cnetboot::framework::health::probe_check_result{
            .healthy = (*dlq == 0U),
            .detail = std::format("dead_letter={}", *dlq)};
      });

  auto metrics = context.components.shared<cnetmod::metrics_collector>();
  context.routes.get("/metrics", cnetmod::metrics_handler(*metrics),
                     cnetboot::framework::web::anonymous());
  context.routes.get("/health/live",
                     cnetboot::framework::health::liveness_handler(),
                     cnetboot::framework::web::anonymous());
  context.routes.get("/health/ready",
                     cnetboot::framework::health::readiness_handler(readiness),
                     cnetboot::framework::web::anonymous());

  auto saas_capsules = std::make_shared<cnetboot::framework::saas::tenant_capsule_store>();
  saas_capsules->put({.tenant_id = tenant->default_tenant, .plan = "enterprise",
                      .allow_thinking = true, .allow_fast_mode = true});
  auto saas_openapi =
      context.components.shared<cnetboot::framework::web::openapi_builder>();

  context.routes.get(
      "/openapi/client.ts",
      [openapi = saas_openapi](cnetmod::http::request_context &req)
          -> cnetmod::task<void> {
        req.text(cnetmod::http::status::ok,
                 cnetboot::framework::web::emit_typescript_sdk(*openapi));
        req.resp().set_header("Content-Type", "text/typescript; charset=utf-8");
        co_return;
      },
      cnetboot::framework::web::anonymous());

  context.routes.get(
      "/docs",
      [openapi = saas_openapi](cnetmod::http::request_context &req)
          -> cnetmod::task<void> {
        req.text(cnetmod::http::status::ok,
                 cnetboot::framework::web::render_docs_html(
                     openapi->info().title, "/openapi.json"));
        req.resp().set_header("Content-Type", "text/html; charset=utf-8");
        co_return;
      },
      cnetboot::framework::web::anonymous());
  auto saas_drain = std::make_shared<cnetboot::framework::saas::drain_tracker>();
  auto saas_api_keys = std::make_shared<cnetboot::tenant::api_key_store>();
  auto saas_workspaces =
      std::make_shared<cnetboot::framework::saas::workspace_directory>();
  cnetboot::tenant::declare_tenant_control_routes(
      context.routes,
      cnetboot::tenant::tenant_control_context{
          .capsules = saas_capsules,
          .api_keys = saas_api_keys,
          .webhooks = std::make_shared<cnetboot::tenant::webhook_dispatcher>(
              cnetboot::tenant::webhook_transport{}),
          .workspaces = saas_workspaces,
          .jobs = std::make_shared<cnetboot::framework::saas::async_job_runner>(saas_drain.get()),
          .openapi = saas_openapi,
      });
  cnetboot::tenant::declare_oidc_auth_routes(
      context.routes,
      cnetboot::tenant::oidc_auth_context{
          .workspaces = saas_workspaces,
          .openapi = saas_openapi,
      });

  auto billing_rails =
      std::make_shared<cnetboot::billing::payment_rail_registry>();
  auto billing_engine =
      std::make_shared<cnetboot::billing::billing_engine>(
          *billing_rails, saas_capsules.get());
  cnetboot::billing::declare_billing_routes(
      context.routes,
      cnetboot::billing::billing_route_context{
          .capsules = saas_capsules,
          .rails = billing_rails,
          .engine = billing_engine,
          .openapi = saas_openapi,
      });

  context.routes.on_unmatched(
      [](cnetmod::http::request_context &request,
         const cnetmod::http::unmatched_request &unmatched)
          -> cnetmod::task<void> {
        cnetboot::framework::web::respond_error(
            request,
            unmatched.status == cnetmod::http::status::method_not_allowed
                ? cnetboot::framework::error::error_code::
                      request_method_not_allowed
                : cnetboot::framework::error::error_code::request_not_found);
        co_return;
      });

  const auto *trace_debug_env = std::getenv("CNETBOOT_TRACE_DEBUG");
  const bool trace_debug_enabled =
      context.components
          .get<cnetmod::application::options_monitor<platform_options>>("platform")
          .current()->trace_debug_log ||
      (trace_debug_env != nullptr && std::string_view{trace_debug_env} == "1");

  // Native cnetmod production edge & observability pipeline (outer -> inner):
  // recover -> request_id -> W3C tracing -> Prometheus metrics -> access_log -> CORS
  context.middleware.push_back(cnetmod::recover());
  context.middleware.push_back(cnetmod::request_id());
  if (auto trace_mw = cnetmod::http::tracing::tracing_middleware({
          .emit_response_traceparent = true,
          .on_end = [](const cnetmod::http::tracing::completed_span &span) {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                span.elapsed).count();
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
      .lv = trace_debug_enabled ? logger::level::info : logger::level::info,
      .format = trace_debug_enabled ? cnetmod::access_log_format::http
                                    : cnetmod::access_log_format::brief,
      .dump = trace_debug_enabled ? cnetmod::access_log_dump::always
                                  : cnetmod::access_log_dump::error_only,
      .redact_sensitive_headers = true,
  }));
  context.middleware.push_back(cnetmod::cors({
      .allow_origins = {"*"},
      .allow_methods = {"GET", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"},
      .allow_headers = {"Content-Type", "Authorization", "X-API-Key",
                        "X-Tenant-Id", "Idempotency-Key", "X-Request-ID",
                        "traceparent"},
      .expose_headers = {"X-Request-ID", "traceparent"},
  }));

  // Application SaaS & security pipeline:
  context.middleware.push_back(
      cnetboot::framework::tenant::tenant_middleware(*tenant));
  context.middleware.push_back(
      cnetboot::tenant::api_key_auth_middleware(saas_api_keys));
  context.middleware.push_back(
      cnetboot::framework::web::trace_debug_middleware(trace_debug_enabled));
  context.middleware.push_back(
      cnetboot::framework::web::distributed_rate_limit_middleware(*edge,
                                                                  rl_store));
  context.middleware.push_back(
      cnetboot::framework::web::idempotency_middleware(
          idem_store,
          cnetboot::framework::web::idempotency_options{
              .trusted_proxies = edge->trusted_proxies,
          }));
  context.middleware.push_back(cnetmod::body_limit(request_body_limit));
  return {};
}

auto platform_module::on_started(
    cnetmod::application::application_runtime &runtime)
    -> cnetmod::task<std::expected<void, std::error_code>> {
  if (migrator_) {
    const auto migrated = co_await migrator_->migrate();
    if (!migrated) {
      logger::critical{"cnetboot: schema migration failed: {}",
                       migrated.error()};
      co_return std::unexpected{std::make_error_code(std::errc::io_error)};
    }
    if (migration_state_) {
      migration_state_->current_version.store(migrated->current_version,
                                              std::memory_order_release);
      migration_state_->completed.store(true, std::memory_order_release);
    }
    logger::info{"cnetboot: schema migrations ready (v{}, applied={}, skipped={})",
                 migrated->current_version, migrated->newly_applied,
                 migrated->already_applied};
  }

  if (flag_loader_) {
    const auto loaded = co_await flag_loader_->sync_once();
    if (loaded) {
      logger::info{"cnetboot: loaded {} runtime feature flag(s)", *loaded};
    } else {
      logger::warn{"cnetboot: initial feature flag sync skipped: {}",
                   loaded.error()};
    }
    auto loader = flag_loader_;
    auto &exec = runtime.executor();
    (void)runtime.spawn_managed(
        "cnetboot-feature-flags-sync",
        [loader, &exec](cnetmod::cancel_token &token)
            -> cnetmod::task<std::expected<void, std::error_code>> {
          while (!token.is_cancelled()) {
            const auto waited =
                co_await exec.sleep(std::chrono::seconds{30}, token);
            if (!waited)
              break;
            const auto synced = co_await loader->sync_once();
            if (!synced) {
              logger::warn{"cnetboot: feature flag sync failed (retaining last snapshot): {}",
                           synced.error()};
            }
          }
          co_return std::expected<void, std::error_code>{};
        });
  }

  if (scheduler_) {
    auto sched = scheduler_;
    auto &exec = runtime.executor();
    const auto spawned = runtime.spawn_managed(
        "cnetboot-outbox-relay",
        [sched, &exec](cnetmod::cancel_token &token)
            -> cnetmod::task<std::expected<void, std::error_code>> {
          while (!token.is_cancelled()) {
            const auto run = co_await sched->run_once("outbox-relay");
            if (!run) {
              logger::warn{"cnetboot: outbox-relay error: {}", run.error()};
            }
            const auto waited =
                co_await exec.sleep(std::chrono::seconds{2}, token);
            if (!waited)
              break;
          }
          co_return std::expected<void, std::error_code>{};
        });
    if (!spawned) {
      logger::warn{"cnetboot: failed to start outbox-relay task: {}",
                   spawned.error().message()};
    }
  }

  co_return std::expected<void, std::error_code>{};
}

} // namespace cnetboot::bootstrap
