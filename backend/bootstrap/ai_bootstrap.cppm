export module cnetboot.bootstrap.ai;

export import cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

class ai_module final : public cnetboot_module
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
};

} // namespace cnetboot::bootstrap
