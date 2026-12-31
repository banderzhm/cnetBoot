module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.bootstrap.kernel;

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
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.sql_debug;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.wire;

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
    [[nodiscard]] virtual auto requirements() const -> std::vector<std::type_index>
    {
        return {};
    }
};

// Registration is confined to startup. Existing explicit bindings win.
class starters
{
    cnetmod::application::component_collection& components_;

public:
    explicit starters(cnetmod::application::component_collection& components)
        : components_{components}
    {}

    template <class T, class Factory>
    auto provide(Factory factory, std::string name = {}, bool enabled = true) -> bool
    {
        if (!enabled || components_.contains<T>(name))
            return false;
        components_.singleton<T>(std::move(name), std::move(factory));
        return true;
    }

    template <class T, class... Required, class Factory>
    auto when_present(Factory factory) -> bool
    {
        return provide<T>(std::move(factory), {}, (components_.contains<Required>() && ...));
    }
};

using starter_hook =
    std::function<std::expected<void, std::string>(cnetmod::application::registration_context&)>;

struct diagnostics_options
{
    std::int64_t slow_job_ms{5000};
    std::int64_t outbox_overdue_ms{60000};
};

struct reload_stats
{
    std::atomic<std::uint64_t> applied{};
    std::atomic<std::uint64_t> rejected{};
    std::atomic<bool> restart_required{};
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
    bool operator==(const platform_options&) const = default;
};

struct durable_wiring_state
{
    std::atomic<bool> durable_saas_store{false};
    std::atomic<bool> durable_billing_store{false};
    std::function<std::string()> billing_metrics;
    std::atomic<bool> durable_gas_bank{false};
    std::atomic<bool> durable_object_storage{false};
};

[[nodiscard]] inline auto primary_source() -> cnetmod::application::repository_options
{
    cnetmod::application::repository_options options{.instance = std::string{primary_data_source}};
    options.policies.observe_statement = framework::observe_sql;
    return options;
}

[[nodiscard]] inline auto soft_deleted_source() -> cnetmod::application::repository_options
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
    auto made = resolver.get<cnetmod::application::repository_factory<T>>().make_repository();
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
    explicit platform_module(
        bool kernel_only = false,
        std::string api_title = "cnetBoot SaaS API",
        std::string api_version = "1.0.0") noexcept
        : kernel_only_{kernel_only},
          api_title_{std::move(api_title)},
          api_version_{std::move(api_version)}
    {}

    [[nodiscard]] auto kernel_only() const noexcept -> bool
    {
        return kernel_only_;
    }

    void declare_offline_contract(const offline_contract_context& context) const override;
    void configure_starters(starter_hook hook)
    {
        starters_ = std::move(hook);
    }

    void set_api_info(std::string title, std::string version)
    {
        api_title_ = std::move(title);
        api_version_ = std::move(version);
    }

    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;

private:
    starter_hook starters_;
    bool kernel_only_{false};
    std::string api_title_{"cnetBoot SaaS API"};
    std::string api_version_{"1.0.0"};
    std::shared_ptr<cnetboot::framework::migration::schema_migrator> migrator_;
    std::shared_ptr<startup_migration_state> migration_state_;
    std::shared_ptr<durable_wiring_state> wiring_state_;
    std::shared_ptr<cnetboot::framework::feature_flags::mysql_feature_flag_loader> flag_loader_;
    void register_health(cnetmod::application::composition_context&);
    void register_metrics(cnetmod::application::composition_context&);
    void register_middleware(cnetmod::application::composition_context&);
    std::shared_ptr<cnetmod::application::mysql_service> mysql_;
    const cnetmod::http::router* routes_{nullptr};
    cnetboot::framework::health::runtime_profile profile_{
        cnetboot::framework::health::runtime_profile::dev_memory
    };
    std::string jwt_secret_;
    std::vector<std::string> cors_allow_origins_;
    bool auto_sync_permissions_{true};
};

// Capture the complete application middleware chain, including extensions.
struct host_finalizer final : cnetmod::application::application_module
{
    using verifier = std::function<std::expected<void, std::string>(
        const cnetmod::http::router&,
        const cnetboot::framework::web::openapi_builder&)>;
    verifier verify;
    auto name() const -> std::string_view override
    {
        return "host_finalizer";
    }
    auto compose(cnetmod::application::composition_context& ctx)
        -> std::expected<void, std::string> override
    {
        scheduler_ = ctx.components.shared<cnetboot::framework::scheduler::distributed_job_scheduler>();
        if (verify)
        {
            auto check = std::exchange(verify, {});
            const auto spec = ctx.components.shared<cnetboot::framework::web::openapi_builder>();
            if (!spec)
                return std::unexpected{"OpenAPI builder unavailable"};
            if (auto verified = check(ctx.routes, *spec); !verified)
                return verified;
        }
        cnetboot::framework::web::wire::finalize_streams(ctx.routes, ctx.middleware);
        return {};
    }
    auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
    auto on_stopping(cnetmod::application::application_runtime&) -> cnetmod::task<void> override
    {
        if (scheduler_)
            scheduler_->stop();
        co_return;
    }

private:
    std::shared_ptr<cnetboot::framework::scheduler::distributed_job_scheduler> scheduler_;
};

// Keep component construction inside the native resolver, so cycles and
// missing dependencies are still diagnosed before the listener starts.
template <class Service, class... Dependencies>
void default_service(cnetmod::application::component_collection& components)
{
    static_assert(std::constructible_from<Service, std::shared_ptr<Dependencies>...>);
    if (!components.contains<Service>())
        components.singleton<Service>([](cnetmod::application::component_resolver& resolver) {
            return std::make_shared<Service>(resolver.shared<Dependencies>()...);
        });
}

using module_catalog_factory = std::function<std::vector<std::shared_ptr<cnetboot_module>>()>;

using native_module_registrar = std::function<void(cnetmod::application::application_builder&)>;

using native_offline_contract_declarator = std::function<void(const offline_contract_context&)>;

struct native_extension
{
    native_module_registrar install;
    native_offline_contract_declarator describe;

    native_extension(native_module_registrar registration, native_offline_contract_declarator contract)
        : install{std::move(registration)},
          describe{std::move(contract)}
    {
        if (!install || !describe)
            throw std::invalid_argument(
                "Native extension requires both registration and contract callbacks");
    }
};

struct bootstrap_options
{
    std::string app_name{"cnetboot"};
    std::string api_title{"cnetBoot SaaS API"};
    std::string api_version{"1.0.0"};
    bool kernel_only{false};
    module_catalog_factory extra_modules;
    std::optional<native_extension> native;
    starter_hook configure_starters;
};

struct offline_contract_bundle
{
    cnetmod::http::router routes;
    std::shared_ptr<framework::web::openapi_builder> openapi;
};

auto build_offline_contract_bundle(
    const std::vector<std::shared_ptr<cnetboot_module>>& catalog,
    const bootstrap_options& options) -> offline_contract_bundle;
void register_modules(
    cnetmod::application::application_builder& builder,
    std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options = {});
auto run_catalog(
    std::string configuration_file,
    std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options) -> int;

} // namespace cnetboot::bootstrap

namespace cnetboot::bootstrap {
auto watch_configuration(cnetmod::application::application_host&, const std::string&) -> std::jthread;
}

CNETMOD_JSON(
    cnetboot::bootstrap::diagnostics_options,
    CNETMOD_JSON_FIELD(slow_job_ms),
    CNETMOD_JSON_FIELD(outbox_overdue_ms))

CNETMOD_JSON(
    cnetboot::bootstrap::platform_options,
    CNETMOD_JSON_FIELD(mapper_directory),
    CNETMOD_JSON_FIELD(runtime_profile),
    CNETMOD_JSON_FIELD(cors_allow_origins),
    CNETMOD_JSON_FIELD(auto_sync_permissions),
    CNETMOD_JSON_FIELD(storage_root),
    CNETMOD_JSON_FIELD(sql_debug_log),
    CNETMOD_JSON_FIELD(slow_query_threshold_ms),
    CNETMOD_JSON_FIELD(trace_debug_log))
