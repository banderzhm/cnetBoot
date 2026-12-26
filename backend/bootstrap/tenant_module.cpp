module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.records;
import cnetboot.framework.saas.redis_gas_bank;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.controller.api_key_auth_middleware;
import cnetboot.tenant.controller.oidc_auth_routes;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.tenant.service.api_key_webhook;

namespace cnetboot::bootstrap {

auto tenant_module::name() const -> std::string_view { return "tenant"; }

auto tenant_module::register_components(
    cnetmod::application::registration_context& context)
    -> std::expected<void, std::string>
{
    cnetmod::application::add_repository<
        cnetboot::framework::saas::tenant_capsule_record>(
        context.components, primary_source());
    cnetmod::application::add_repository<
        cnetboot::framework::saas::gas_ledger_record>(
        context.components, primary_source());

    context.components.singleton<cnetboot::framework::saas::tenant_capsule_store>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::framework::saas::tenant_capsule_store>();
        });

    context.components
        .singleton<cnetboot::framework::saas::mysql_tenant_capsule_sync>(
            [](cnetmod::application::component_resolver& resolver) {
                auto& store =
                    resolver.get<cnetboot::framework::saas::tenant_capsule_store>();
                return std::make_shared<
                    cnetboot::framework::saas::mysql_tenant_capsule_sync>(
                    owned_repository<
                        cnetboot::framework::saas::tenant_capsule_record>(resolver),
                    store);
            });

    context.components
        .singleton<cnetboot::framework::saas::mysql_gas_ledger_writer>(
            [](cnetmod::application::component_resolver& resolver) {
                return std::make_shared<
                    cnetboot::framework::saas::mysql_gas_ledger_writer>(
                    owned_repository<
                        cnetboot::framework::saas::gas_ledger_record>(resolver));
            });

    context.components.singleton<cnetboot::framework::saas::redis_gas_bank>(
        [](cnetmod::application::component_resolver& resolver) {
            auto& redis = resolver.get<cnetmod::redis::redis_template>(
                std::string{session_cache});
            return std::make_shared<cnetboot::framework::saas::redis_gas_bank>(redis);
        });

    context.components.singleton<cnetboot::framework::saas::hierarchy_directory>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::framework::saas::hierarchy_directory>();
        });

    context.components.singleton<cnetboot::framework::saas::drain_tracker>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::framework::saas::drain_tracker>();
        });

    context.components.singleton<cnetboot::tenant::api_key_store>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::tenant::api_key_store>();
        });

    context.components.singleton<cnetboot::framework::saas::workspace_directory>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::framework::saas::workspace_directory>();
        });

    return {};
}

auto tenant_module::compose(cnetmod::application::composition_context& context)
    -> std::expected<void, std::string>
{
    const auto tenant = context.components
                            .get<cnetmod::application::options_monitor<
                                cnetboot::framework::tenant::tenant_options>>("tenant")
                            .current();

    auto capsules =
        context.components.shared<cnetboot::framework::saas::tenant_capsule_store>();
    capsules->put({
        .tenant_id = tenant->default_tenant,
        .plan = "enterprise",
        .allow_thinking = true,
        .allow_fast_mode = true,
    });

    capsule_sync_ = context.components.shared<
        cnetboot::framework::saas::mysql_tenant_capsule_sync>();
    (void)context.components.shared<
        cnetboot::framework::saas::mysql_gas_ledger_writer>();
    (void)context.components.shared<cnetboot::framework::saas::redis_gas_bank>();

    if (auto wiring = context.components.shared<durable_wiring_state>())
    {
        wiring->durable_saas_store.store(true, std::memory_order_release);
        wiring->durable_gas_bank.store(true, std::memory_order_release);
    }

    auto openapi =
        context.components.shared<cnetboot::framework::web::openapi_builder>();
    auto drain =
        context.components.shared<cnetboot::framework::saas::drain_tracker>();
    auto api_keys = context.components.shared<cnetboot::tenant::api_key_store>();
    auto workspaces =
        context.components.shared<cnetboot::framework::saas::workspace_directory>();

    cnetboot::tenant::declare_tenant_control_routes(
        context.routes,
        cnetboot::tenant::tenant_control_context{
            .capsules = capsules,
            .api_keys = api_keys,
            .webhooks = std::make_shared<cnetboot::tenant::webhook_dispatcher>(
                cnetboot::tenant::webhook_transport{}),
            .workspaces = workspaces,
            .jobs = std::make_shared<cnetboot::framework::saas::async_job_runner>(
                drain.get()),
            .openapi = openapi,
        });

    cnetboot::tenant::declare_oidc_auth_routes(
        context.routes,
        cnetboot::tenant::oidc_auth_context{
            .workspaces = workspaces,
            .openapi = openapi,
        });

    context.middleware.push_back(
        cnetboot::tenant::api_key_auth_middleware(std::move(api_keys)));
    return {};
}

auto tenant_module::on_started(
    cnetmod::application::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    if (capsule_sync_)
    {
        const auto synced = co_await capsule_sync_->sync_once();
        if (synced)
        {
            logger::info{"cnetboot: synchronized {} tenant capsule(s) from MySQL",
                         *synced};
        }
        else
        {
            logger::warn{"cnetboot: initial tenant capsule sync skipped: {}",
                         synced.error()};
        }

        auto sync = capsule_sync_;
        auto& exec = runtime.executor();
        (void)runtime.spawn_managed(
            "cnetboot-tenant-capsule-sync",
            [sync, &exec](cnetmod::cancel_token& token)
                -> cnetmod::task<std::expected<void, std::error_code>>
            {
                while (!token.is_cancelled())
                {
                    const auto waited =
                        co_await exec.sleep(std::chrono::seconds{60}, token);
                    if (!waited)
                        break;
                    const auto count = co_await sync->sync_once();
                    if (!count)
                    {
                        logger::warn{
                            "cnetboot: tenant capsule refresh failed (retaining snapshot): {}",
                            count.error()};
                    }
                }
                co_return std::expected<void, std::error_code>{};
            });
    }
    co_return std::expected<void, std::error_code>{};
}

} // namespace cnetboot::bootstrap
