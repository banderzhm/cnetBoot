module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.mysql;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.health.preflight;
import cnetboot.framework.migration;
import cnetboot.framework.migration.mysql;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace health = fw::health;
} // namespace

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

} // namespace cnetboot::bootstrap
