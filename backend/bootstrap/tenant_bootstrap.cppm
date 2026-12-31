export module cnetboot.bootstrap.tenant;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.module_bindings;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.security.secret_vault;
import cnetboot.tenant.domain.tenant_persistence;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::bootstrap {

class tenant_module final : public binding_module<tenant_module>
{
public:
    static constexpr bool needs_business_platform = true;
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto prepare(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;
    void bind(module_builder& builder) const;
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
    [[nodiscard]] auto on_stopping(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<void> override;

private:
    static void register_transports(cnetmod::application::registration_context& context);
    static void bind_oidc(module_builder& builder);
    auto configure_jobs(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;

    std::shared_ptr<cnetboot::framework::saas::mysql_tenant_capsule_sync> capsule_sync_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    std::shared_ptr<cnetboot::framework::saas::drain_tracker> drain_;
    std::shared_ptr<cnetboot::tenant::tenant_snapshot_reader> snapshot_reader_;
    std::shared_ptr<cnetboot::tenant::api_key_store> api_keys_;
    std::shared_ptr<cnetboot::tenant::webhook_dispatcher> webhooks_;
    std::shared_ptr<cnetboot::tenant::webhook_resource_store> webhook_store_;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces_;
    std::shared_ptr<cnetboot::security::secret_vault> vault_;
    std::shared_ptr<cnetboot::framework::mq::message_queue> mq_;
    cnetboot::framework::config::mq_options mq_options_;
};

} // namespace cnetboot::bootstrap
