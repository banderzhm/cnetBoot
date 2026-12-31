export module cnetboot.bootstrap.tenant;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.module_bindings;

import std;
import cnetboot.framework.saas.async_job;
import cnetboot.tenant.service.job_service;
import cnetboot.tenant.service.workspace_service;
import cnetboot.tenant.mapper.tenant_mapper;
import cnetboot.tenant.service.file_service;
import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.tenant.service.webhook_resource_service;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.saas.hierarchy_scope;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.security.secret_vault;
import cnetboot.tenant.mapper.tenant_snapshot_mapper;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::bootstrap {

class tenant_module final
    : public module<
          tenant_module,
          tenant::api_key_store,
          framework::saas::workspace_directory,
          framework::saas::tenant_lifecycle_coordinator,
          inject<tenant::job_service, framework::saas::async_job_runner>,
          inject<tenant::api_key_service, tenant::api_key_store, tenant::tenant_mapper>,
          inject<tenant::workspace_service, framework::saas::workspace_directory, tenant::tenant_mapper>,
          inject<tenant::file_service, framework::storage::object_storage>,
          inject<
              tenant::tenant_lifecycle_service,
              framework::saas::tenant_lifecycle_coordinator,
              framework::storage::object_storage>,
          inject<
              tenant::webhook_resource_service,
              tenant::webhook_resource_store,
              tenant::webhook_dispatcher,
              security::secret_vault>>
{
public:
    static constexpr bool needs_business_platform = true;
    static constexpr std::string_view module_name{"tenant"};
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] static auto configure_components(cnetmod::application::registration_context& context)
        -> std::expected<void, std::string>;
    [[nodiscard]] auto prepare(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;
    static void bind(module_builder& module);
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
    [[nodiscard]] auto on_stopping(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<void> override;

private:
    static void register_transports(cnetmod::application::registration_context& context);
    auto configure_jobs(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;

    std::shared_ptr<cnetboot::framework::saas::mysql_tenant_capsule_sync> capsule_sync_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    std::shared_ptr<cnetboot::framework::saas::drain_tracker> drain_;
    std::shared_ptr<cnetboot::tenant::tenant_snapshot_mapper> snapshot_reader_;
    std::shared_ptr<cnetboot::tenant::api_key_store> api_keys_;
    std::shared_ptr<cnetboot::tenant::webhook_dispatcher> webhooks_;
    std::shared_ptr<cnetboot::tenant::webhook_resource_store> webhook_store_;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces_;
    std::shared_ptr<cnetboot::security::secret_vault> vault_;
    std::shared_ptr<cnetboot::framework::mq::message_queue> mq_;
    cnetboot::framework::config::mq_options mq_options_;
};

} // namespace cnetboot::bootstrap
