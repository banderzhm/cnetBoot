
export module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.migration;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.system.service.login_guard;

export namespace cnetboot::bootstrap {


inline constexpr std::string_view primary_data_source{"primary"};


inline constexpr std::string_view session_cache{"primary"};


inline constexpr std::string_view business_statements{"business"};


struct platform_options
{
    std::string mapper_directory{"mapper"};
    bool sql_debug_log{false};
    std::int64_t slow_query_threshold_ms{200};
    bool trace_debug_log{false};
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

class platform_module final : public cnetmod::application::application_module
{
public:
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
    std::shared_ptr<cnetboot::framework::migration::schema_migrator> migrator_;
    std::shared_ptr<startup_migration_state> migration_state_;
    std::shared_ptr<cnetboot::framework::scheduler::distributed_job_scheduler> scheduler_;
    std::shared_ptr<cnetboot::framework::feature_flags::mysql_feature_flag_loader> flag_loader_;
};


struct identity_options
{

    cnetboot::system::login_protection_options login;

    std::int64_t principal_cache_seconds{30};
};


class identity_module final : public cnetmod::application::application_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
};


class ai_module final : public cnetmod::application::application_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
};


class chat_module final : public cnetmod::application::application_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    [[nodiscard]] auto compose(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string> override;
};

} // namespace cnetboot::bootstrap
