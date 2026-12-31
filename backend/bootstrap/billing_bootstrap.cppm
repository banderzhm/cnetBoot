export module cnetboot.bootstrap.billing;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
export import cnetboot.bootstrap.tenant;

import std;
import cnetboot.billing.service.billing_service;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.billing.mapper.billing_mapper;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.scheduler.job_scheduler;

export namespace cnetboot::bootstrap {

class billing_module final : public module<billing_module,
    inject<billing::billing_service, billing::billing_engine>>
{
public:
    static constexpr bool needs_business_platform = true;
    using dependencies = requires_modules<tenant_module>;

    static constexpr std::string_view module_name{"billing"};
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] static auto configure_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string>;
    [[nodiscard]] auto prepare(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;
    static void bind(module_builder& module);
    [[nodiscard]] auto on_started(cnetmod::application::application_runtime& runtime)
        -> cnetmod::task<std::expected<void, std::error_code>> override;

private:
    std::shared_ptr<cnetboot::framework::scheduler::distributed_job_scheduler> scheduler_;
    std::shared_ptr<cnetboot::billing::billing_engine> engine_;
    std::shared_ptr<cnetboot::billing::billing_mapper> mapper_;
};

} // namespace cnetboot::bootstrap
