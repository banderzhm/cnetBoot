module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.bootstrap.modules;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetboot.billing.mapper;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.web.openapi;
import cnetboot.system.service.login_guard;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::bootstrap {

class tenant_module final : public cnetboot_module
{
public:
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

class billing_module final : public cnetboot_module
{
public:
    using dependencies = type_list<tenant_module>;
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

private:
    std::shared_ptr<cnetboot::framework::scheduler::distributed_job_scheduler> scheduler_;
    std::shared_ptr<cnetboot::billing::billing_engine> engine_;
    std::shared_ptr<cnetboot::billing::billing_mapper> mapper_;
};

struct identity_options
{
    cnetboot::system::login_protection_options login;
    std::int64_t principal_cache_seconds{30};
};

class identity_module final : public cnetboot_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    void declare_offline_contract(const offline_contract_context& context) const override;
};

class ai_module final : public cnetboot_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    void declare_offline_contract(const offline_contract_context& context) const override;
};

class chat_module final : public cnetboot_module
{
public:
    using dependencies = type_list<ai_module>;
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    void declare_offline_contract(const offline_contract_context& context) const override;
};

/// Single source of truth for all registered cnetBoot modules.
/// Used identically by `serve`, `doctor`, and `export-artifacts`.
[[nodiscard]] inline auto make_module_catalog()
    -> std::vector<std::shared_ptr<cnetboot_module>>
{
    std::vector<std::shared_ptr<cnetboot_module>> catalog;
    catalog.push_back(std::make_shared<platform_module>());
    catalog.push_back(std::make_shared<tenant_module>());
    catalog.push_back(std::make_shared<billing_module>());
    catalog.push_back(std::make_shared<identity_module>());
    catalog.push_back(std::make_shared<ai_module>());
    catalog.push_back(std::make_shared<chat_module>());
    return catalog;
}

inline void register_all_modules(cnetmod::application::application_builder& builder)
{
    register_modules(builder, make_module_catalog());
}

} // namespace cnetboot::bootstrap

CNETMOD_JSON(cnetboot::bootstrap::identity_options,
    CNETMOD_JSON_FIELD(login),
    CNETMOD_JSON_FIELD(principal_cache_seconds))
