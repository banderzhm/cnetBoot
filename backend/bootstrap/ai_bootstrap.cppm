export module cnetboot.bootstrap.ai;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.module_bindings;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

class ai_module final : public binding_module<ai_module>
{
public:
    static constexpr bool needs_business_platform = true;
    [[nodiscard]] auto name() const -> std::string_view override;
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] auto register_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string> override;
    void bind(module_builder& builder) const;
};

} // namespace cnetboot::bootstrap
