export module cnetboot.bootstrap.tenant;

export import cnetboot.bootstrap.kernel;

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
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::bootstrap {

class tenant_module final : public cnetboot_module
{
public:
    static constexpr bool needs_business_platform = true;
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    void declare_offline_contract(const offline_contract_context& context) const override;
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
    [[nodiscard]] auto on_stopping(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<void> override;

private:
    std::shared_ptr<cnetboot::framework::saas::mysql_tenant_capsule_sync> capsule_sync_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    std::shared_ptr<cnetboot::framework::saas::drain_tracker> drain_;
    std::shared_ptr<cnetboot::tenant::tenant_mapper> tenant_mapper_;
    std::shared_ptr<cnetboot::tenant::api_key_store> api_keys_;
    std::shared_ptr<cnetboot::tenant::webhook_dispatcher> webhooks_;
    std::shared_ptr<cnetboot::tenant::webhook_resource_store> webhook_store_;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces_;
    std::shared_ptr<cnetboot::security::secret_vault> vault_;
    std::shared_ptr<cnetboot::framework::mq::message_queue> mq_;
    cnetboot::framework::config::mq_options mq_options_;
};

} // namespace cnetboot::bootstrap
