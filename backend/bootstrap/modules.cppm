module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.health.preflight;
import cnetboot.framework.migration;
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


inline constexpr std::string_view primary_data_source{"primary"};


inline constexpr std::string_view session_cache{"primary"};


inline constexpr std::string_view business_statements{"business"};


struct offline_contract_context
{
    cnetmod::http::router& routes;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces;
};


/// Base class for all cnetBoot modules. Unifies runtime composition, strong-typed
/// option validation, and offline contract/OpenAPI/RBAC declaration in one catalog.
class cnetboot_module : public cnetmod::application::application_module
{
public:
    virtual void declare_offline_contract(const offline_contract_context&) const {}
};


struct platform_options
{
    std::string mapper_directory{"mapper"};
    std::string runtime_profile{"dev_memory"};
    std::vector<std::string> cors_allow_origins{"*"};
    bool auto_sync_permissions{true};
    std::string storage_root{"data/storage"};
    bool sql_debug_log{false};
    std::int64_t slow_query_threshold_ms{200};
    bool trace_debug_log{false};
};


struct durable_wiring_state
{
    std::atomic<bool> durable_saas_store{false};
    std::atomic<bool> durable_billing_store{false};
    std::atomic<bool> durable_gas_bank{false};
    std::atomic<bool> durable_object_storage{false};
};


[[nodiscard]] inline auto primary_source() -> cnetmod::application::repository_options
{
    return cnetmod::application::repository_options{
        .instance = std::string{primary_data_source}};
}


[[nodiscard]] inline auto soft_deleted_source()
    -> cnetmod::application::repository_options
{
    cnetmod::orm::logical_delete_config deleted_at;
    deleted_at.field_name = "deleted_at";
    deleted_at.mode = cnetmod::orm::logical_delete_mode::nullable_datetime;
    auto options = primary_source();
    options.policies.logical_delete_policy = std::move(deleted_at);
    return options;
}


template <class T>
[[nodiscard]] auto owned_repository(cnetmod::application::component_resolver& resolver)
    -> cnetmod::application::managed_repository<T>
{
    auto made =
        resolver.get<cnetmod::application::repository_factory<T>>().make_repository();
    if (!made)
        throw std::system_error(made.error(), "repository handle cannot be created");
    return std::move(*made);
}


struct startup_migration_state
{
    std::atomic<bool> completed{false};
    std::atomic<std::int64_t> current_version{0};
};

class platform_module final : public cnetboot_module
{
public:
    explicit platform_module(bool kernel_only = false) noexcept
        : kernel_only_{kernel_only}
    {}

    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;

private:
    bool kernel_only_{false};
    std::shared_ptr<cnetboot::framework::migration::schema_migrator> migrator_;
    std::shared_ptr<startup_migration_state> migration_state_;
    std::shared_ptr<durable_wiring_state> wiring_state_;
    std::shared_ptr<cnetboot::framework::scheduler::distributed_job_scheduler> scheduler_;
    std::shared_ptr<cnetboot::framework::feature_flags::mysql_feature_flag_loader> flag_loader_;
    std::shared_ptr<cnetboot::framework::mq::message_queue> mq_;
    cnetboot::framework::config::mq_options mq_options_;
    std::shared_ptr<cnetmod::application::mysql_service> mysql_;
    const cnetmod::http::router* routes_{nullptr};
    cnetboot::framework::health::runtime_profile profile_{
        cnetboot::framework::health::runtime_profile::dev_memory};
    std::string jwt_secret_;
    std::vector<std::string> cors_allow_origins_;
    bool auto_sync_permissions_{true};
};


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

inline void register_modules(
    cnetmod::application::application_builder& builder,
    const std::vector<std::shared_ptr<cnetboot_module>>& catalog)
{
    for (const auto& mod : catalog)
    {
        if (mod)
            builder.add_module(mod);
    }
}

inline void register_all_modules(cnetmod::application::application_builder& builder)
{
    register_modules(builder, make_module_catalog());
}

} // namespace cnetboot::bootstrap

CNETMOD_JSON(cnetboot::bootstrap::platform_options,
    CNETMOD_JSON_FIELD(mapper_directory),
    CNETMOD_JSON_FIELD(runtime_profile),
    CNETMOD_JSON_FIELD(cors_allow_origins),
    CNETMOD_JSON_FIELD(auto_sync_permissions),
    CNETMOD_JSON_FIELD(storage_root),
    CNETMOD_JSON_FIELD(sql_debug_log),
    CNETMOD_JSON_FIELD(slow_query_threshold_ms),
    CNETMOD_JSON_FIELD(trace_debug_log))

CNETMOD_JSON(cnetboot::bootstrap::identity_options,
    CNETMOD_JSON_FIELD(login),
    CNETMOD_JSON_FIELD(principal_cache_seconds))
