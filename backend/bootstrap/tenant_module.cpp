module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.outbox;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.records;
import cnetboot.framework.saas.redis_gas_bank;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.storage.s3_object_storage;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.controller.api_key_auth_middleware;
import cnetboot.tenant.controller.oidc_auth_routes;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.webhook_resource_store;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
namespace tenant_ctx = cnetboot::framework::tenant;
namespace tenant_mod = cnetboot::tenant;

} // namespace

auto tenant_module::name() const -> std::string_view { return "tenant"; }

void tenant_module::configure_options(app::options_registry& options)
{
    namespace cfg = cnetboot::framework::config;
    options.section<cfg::storage_options>(std::string{cfg::storage_section_name})
        .validate(cfg::validate_storage_options);
    options.section<cfg::oidc_options>(std::string{cfg::oidc_section_name})
        .validate(cfg::validate_oidc_options);
}

auto tenant_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;

    app::add_repository<saas::tenant_capsule_record>(di, primary_source());
    app::add_repository<saas::gas_ledger_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_api_key_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_webhook_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_workspace_invite_record>(di, primary_source());

    di.singleton<tenant_mod::tenant_mapper>([](app::component_resolver& r) {
        return std::make_shared<tenant_mod::tenant_mapper>(
            owned_repository<tenant_mod::saas_api_key_record>(r),
            owned_repository<tenant_mod::saas_webhook_record>(r),
            owned_repository<tenant_mod::saas_workspace_invite_record>(r));
    });

    di.singleton<saas::tenant_capsule_store>([](app::component_resolver&) {
        return std::make_shared<saas::tenant_capsule_store>();
    });

    di.singleton<saas::mysql_tenant_capsule_sync>([](app::component_resolver& r) {
        return std::make_shared<saas::mysql_tenant_capsule_sync>(
            owned_repository<saas::tenant_capsule_record>(r),
            r.get<saas::tenant_capsule_store>());
    });

    di.singleton<saas::mysql_gas_ledger_writer>([](app::component_resolver& r) {
        return std::make_shared<saas::mysql_gas_ledger_writer>(
            owned_repository<saas::gas_ledger_record>(r));
    });

    di.singleton<saas::redis_gas_bank>([](app::component_resolver& r) {
        auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
        return std::make_shared<saas::redis_gas_bank>(redis);
    });

    di.singleton<saas::gas_bank>([](app::component_resolver& r) -> std::shared_ptr<saas::gas_bank> {
        return r.shared<saas::redis_gas_bank>();
    });

    di.singleton<saas::event_spine>([](app::component_resolver& r) {
        namespace outbox = cnetboot::framework::outbox;
        auto spine = std::make_shared<saas::event_spine>();
        auto store = r.shared<outbox::outbox_store>();
        spine->add_reactor({
            .name = "outbox-durable-sink",
            .topic_pattern = "*",
            .handler = [store](const saas::tenant_event& ev) -> cnetmod::task<bool> {
                const auto saved = co_await store->append(outbox::outbox_event{
                    .tenant_id = ev.tenant_id,
                    .aggregate_type = ev.aggregate_type,
                    .aggregate_id = ev.aggregate_id,
                    .event_type = ev.event_type,
                    .payload_json = ev.payload_json,
                    .next_attempt_at_ms = ev.occurred_at_ms,
                });
                co_return saved.has_value();
            },
        });
        return spine;
    });

    di.singleton<saas::hierarchy_directory>([](app::component_resolver&) {
        return std::make_shared<saas::hierarchy_directory>();
    });

    di.singleton<saas::drain_tracker>([](app::component_resolver&) {
        return std::make_shared<saas::drain_tracker>();
    });

    di.singleton<tenant_mod::api_key_store>([](app::component_resolver&) {
        return std::make_shared<tenant_mod::api_key_store>();
    });

    di.singleton<saas::workspace_directory>([](app::component_resolver&) {
        return std::make_shared<saas::workspace_directory>();
    });

    di.singleton<tenant_mod::webhook_resource_store>([](app::component_resolver& r) {
        return std::make_shared<tenant_mod::webhook_resource_store>(
            r.shared<tenant_mod::tenant_mapper>());
    });

    const auto jwt_secret = context.configuration.security.jwt.secret;
    di.singleton<cnetboot::security::secret_vault>([jwt_secret](app::component_resolver&) {
        auto vault = std::make_shared<cnetboot::security::secret_vault>();
        const auto* env_key = std::getenv("CNETBOOT_VAULT_KEY");
        const std::string_view material =
            (env_key != nullptr && *env_key != '\0')
                ? std::string_view{env_key}
                : (!jwt_secret.empty() ? std::string_view{jwt_secret}
                                       : std::string_view{"cnetboot-dev-vault-key"});
        (void)vault->add_passphrase_key("v1", material, true);
        return vault;
    });

    di.singleton<saas::tenant_lifecycle_coordinator>([](app::component_resolver&) {
        return std::make_shared<saas::tenant_lifecycle_coordinator>();
    });

    di.singleton<cnetboot::framework::storage::object_storage>(
        [](app::component_resolver& r)
            -> std::shared_ptr<cnetboot::framework::storage::object_storage>
        {
            namespace cfg = cnetboot::framework::config;
            namespace st = cnetboot::framework::storage;
            const auto storage =
                r.get<app::options_monitor<cfg::storage_options>>(
                    cfg::storage_section_name).current();
            if (storage->backend == "s3")
            {
                logger::info{"cnetboot: object storage backend=s3 endpoint={} bucket={}",
                             storage->s3_endpoint, storage->s3_bucket};
                return std::make_shared<st::s3_object_storage>(
                    st::s3_storage_config{
                        .endpoint = storage->s3_endpoint,
                        .region = storage->s3_region,
                        .bucket = storage->s3_bucket,
                        .access_key_id = storage->s3_access_key_id,
                        .secret_access_key = storage->s3_secret_access_key,
                        .path_style = storage->s3_path_style,
                    },
                    st::s3_http_transport{});
            }
            logger::info{"cnetboot: object storage backend=local root={}",
                         storage->local_root};
            return std::make_shared<st::local_object_storage>(storage->local_root);
        });

    return {};
}

auto tenant_module::compose(app::composition_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    const auto tenant_opts =
        di.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();

    auto capsules = di.shared<saas::tenant_capsule_store>();
    capsules->put({
        .tenant_id = tenant_opts->default_tenant,
        .plan = "enterprise",
        .allow_thinking = true,
        .allow_fast_mode = true,
    });

    capsule_sync_ = di.shared<saas::mysql_tenant_capsule_sync>();
    (void)di.shared<saas::mysql_gas_ledger_writer>();
    (void)di.shared<saas::redis_gas_bank>();

    if (auto wiring = di.shared<durable_wiring_state>())
    {
        wiring->durable_saas_store.store(true, std::memory_order_release);
        wiring->durable_gas_bank.store(true, std::memory_order_release);
        wiring->durable_object_storage.store(true, std::memory_order_release);
    }

    auto openapi = di.shared<web::openapi_builder>();
    auto drain = di.shared<saas::drain_tracker>();
    auto api_keys = di.shared<tenant_mod::api_key_store>();
    auto workspaces = di.shared<saas::workspace_directory>();
    auto webhook_store = di.shared<tenant_mod::webhook_resource_store>();
    auto vault = di.shared<cnetboot::security::secret_vault>();
    auto lifecycle = di.shared<saas::tenant_lifecycle_coordinator>();
    auto storage = di.shared<cnetboot::framework::storage::object_storage>();

    tenant_mod::declare_tenant_control_routes(context.routes, {
        .capsules = capsules,
        .api_keys = api_keys,
        .webhooks = std::make_shared<tenant_mod::webhook_dispatcher>(
            tenant_mod::webhook_transport{}),
        .webhook_store = std::move(webhook_store),
        .vault = std::move(vault),
        .lifecycle = std::move(lifecycle),
        .storage = std::move(storage),
        .workspaces = workspaces,
        .jobs = std::make_shared<saas::async_job_runner>(drain.get()),
        .openapi = openapi,
    });

    namespace cfg = cnetboot::framework::config;
    const auto oidc_cfg =
        di.get<app::options_monitor<cfg::oidc_options>>(cfg::oidc_section_name).current();
    std::map<std::string, tenant_mod::oidc_provider_config, std::less<>> oidc_providers;
    for (const auto& p : oidc_cfg->providers)
    {
        oidc_providers.emplace(p.name, tenant_mod::oidc_provider_config{
            .name = p.name,
            .authorize_url = p.authorize_url,
            .token_url = p.token_url,
            .client_id = p.client_id,
            .redirect_uri = p.redirect_uri,
            .scopes = p.scopes,
        });
    }

    tenant_mod::declare_oidc_auth_routes(context.routes, {
        .providers = std::move(oidc_providers),
        .workspaces = workspaces,
        .openapi = openapi,
    });

    context.middleware.push_back(
        tenant_mod::api_key_auth_middleware(std::move(api_keys)));
    return {};
}

auto tenant_module::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    if (capsule_sync_)
    {
        const auto synced = co_await capsule_sync_->sync_once();
        if (synced)
        {
            logger::info{"cnetboot: synchronized {} tenant capsule(s) from MySQL", *synced};
        }
        else
        {
            logger::warn{"cnetboot: initial tenant capsule sync skipped: {}", synced.error()};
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
                    if (!co_await exec.sleep(std::chrono::seconds{60}, token))
                        break;
                    if (const auto count = co_await sync->sync_once(); !count)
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
