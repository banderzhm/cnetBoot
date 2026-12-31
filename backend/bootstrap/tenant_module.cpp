module cnetboot.bootstrap.tenant;

import std;
import cnetboot.tenant.service.job_service;
import cnetboot.tenant.controller.api_key_controller;
import cnetboot.tenant.controller.webhook_controller;
import cnetboot.tenant.controller.workspace_controller;
import cnetboot.tenant.controller.job_controller;
import cnetboot.tenant.controller.file_controller;
import cnetboot.tenant.service.oidc_auth_service;
import cnetboot.tenant.service.workspace_service;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.error;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.mq.message_queue;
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
import cnetboot.platform.metering.mysql_ledger;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.controller.api_key_auth_middleware;
import cnetboot.tenant.controller.oidc_auth_controller;
import cnetboot.tenant.controller.tenant_control_controller;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.mapper.tenant_mapper;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.file_service;
import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.webhook_resource_store;
import cnetboot.tenant.service.webhook_resource_service;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
namespace tenant_ctx = cnetboot::framework::tenant;
namespace tenant_mod = cnetboot::tenant;

} // namespace

void tenant_module::configure_options(app::options_registry& options)
{
    namespace cfg = cnetboot::framework::config;
    options.section<cfg::storage_options>(std::string{cfg::storage_section_name})
        .validate(cfg::validate_storage_options);
    options.section<cfg::oidc_options>(std::string{cfg::oidc_section_name})
        .validate(cfg::validate_oidc_options);
}

auto tenant_module::configure_components(app::registration_context& context)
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

    di.singleton<saas::tenant_capsule_store>(
        [](app::component_resolver&) { return std::make_shared<saas::tenant_capsule_store>(); });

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
                if (ev.outbox_committed)
                    co_return true;
                const auto saved = co_await store->append(
                    outbox::outbox_event{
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

    di.singleton<saas::hierarchy_directory>(
        [](app::component_resolver&) { return std::make_shared<saas::hierarchy_directory>(); });

    di.singleton<tenant_mod::webhook_resource_store>([](app::component_resolver& r) {
        return std::make_shared<tenant_mod::webhook_resource_store>(r.shared<tenant_mod::tenant_mapper>());
    });

    const auto jwt_secret = context.configuration.security.jwt.secret;
    di.singleton<cnetboot::security::secret_vault>([jwt_secret](app::component_resolver&) {
        auto vault = std::make_shared<cnetboot::security::secret_vault>();
        const auto* env_key = std::getenv("CNETBOOT_VAULT_KEY");
        const std::string_view material = (env_key != nullptr && *env_key != '\0')
            ? std::string_view{env_key}
            : (!jwt_secret.empty() ? std::string_view{jwt_secret}
                                   : std::string_view{"cnetboot-dev-vault-key"});
        (void)vault->add_passphrase_key("v1", material, true);
        return vault;
    });

    register_transports(context);

    di.singleton<saas::async_job_runner>([](app::component_resolver& r) {
        return std::make_shared<saas::async_job_runner>(r.shared<saas::drain_tracker>().get());
    });
    return {};
}

auto tenant_module::prepare(app::composition_context& context) -> std::expected<void, std::string>
{
    auto& di = context.components;
    const auto tenant_opts = di.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();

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

    auto storage = di.shared<cnetboot::framework::storage::object_storage>();
    if (auto wiring = di.shared<durable_wiring_state>())
    {
        wiring->durable_saas_store.store(true, std::memory_order_release);
        wiring->durable_gas_bank.store(true, std::memory_order_release);
        wiring->durable_object_storage.store(storage && storage->durable(), std::memory_order_release);
    }

    auto drain = di.shared<saas::drain_tracker>();
    auto workspaces = di.shared<saas::workspace_directory>();
    auto webhooks = di.shared<tenant_mod::webhook_dispatcher>();
    auto webhook_store = di.shared<tenant_mod::webhook_resource_store>();
    auto tenant_mapper = di.shared<tenant_mod::tenant_mapper>();
    auto vault = di.shared<cnetboot::security::secret_vault>();

    capsules_ = capsules;
    drain_ = drain;
    snapshot_reader_ = tenant_mapper;
    api_keys_ = di.shared<tenant_mod::api_key_store>();
    webhooks_ = webhooks;
    webhook_store_ = webhook_store;
    workspaces_ = workspaces;
    vault_ = vault;
    mq_ = di.shared<cnetboot::framework::mq::message_queue>();
    mq_options_ = *di.get<app::options_monitor<cnetboot::framework::config::mq_options>>(
                         cnetboot::framework::config::mq_section_name)
                       .current();

    if (auto jobs = configure_jobs(context); !jobs)
        return std::unexpected{jobs.error()};

    context.middleware.push_back(
        tenant_mod::api_key_auth_middleware(di.shared<tenant_mod::api_key_service>()));
    return {};
}

void tenant_module::bind(module_builder& module)
{
    tenant_mod::bind_api_key(module.service<tenant_mod::api_key_service>());
    tenant_mod::bind_webhook(module.service<tenant_mod::webhook_resource_service>());
    tenant_mod::bind_workspace(module.service<tenant_mod::workspace_service>());
    tenant_mod::bind_job(module.service<tenant_mod::job_service>());
    tenant_mod::bind_lifecycle(module.service<tenant_mod::tenant_lifecycle_service>());
    tenant_mod::bind_file(module.service<tenant_mod::file_service>());
    tenant_mod::bind_oidc(module.service<tenant_mod::oidc_auth_service>());
}

} // namespace cnetboot::bootstrap
