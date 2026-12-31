export module cnetboot.bootstrap.ai;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.module_bindings;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

class ai_module final : public module<ai_module>
{
public:
    static constexpr bool needs_business_platform = true;
    static constexpr std::string_view module_name{"ai"};
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] static auto configure_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string>;
    static void bind(module_builder& module);
};

} // namespace cnetboot::bootstrap
