export module cnetboot.bootstrap.billing;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
export import cnetboot.bootstrap.tenant;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.billing.mapper;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.scheduler.job_scheduler;

export namespace cnetboot::bootstrap {

class billing_module final : public cnetboot_module
{
public:
    static constexpr bool needs_business_platform = true;
    using dependencies = type_list<tenant_module>;
    auto requirements() const -> std::vector<std::type_index> override
    {
        return module_types(dependencies{});
    }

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

} // namespace cnetboot::bootstrap
