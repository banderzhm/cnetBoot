export module cnetboot.bootstrap.chat;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
export import cnetboot.bootstrap.ai;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

class chat_module final : public module<chat_module>
{
public:
    static constexpr bool needs_business_platform = true;
    using dependencies = requires_modules<ai_module>;

    static constexpr std::string_view module_name{"chat"};
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] static auto configure_components(
        cnetmod::application::registration_context& context)
        -> std::expected<void, std::string>;
    [[nodiscard]] auto prepare(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;
    static void bind(module_builder& module);
};

} // namespace cnetboot::bootstrap
