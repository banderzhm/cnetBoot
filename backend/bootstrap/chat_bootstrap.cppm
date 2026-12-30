export module cnetboot.bootstrap.chat;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
export import cnetboot.bootstrap.ai;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

class chat_module final : public cnetboot_module
{
public:
    static constexpr bool needs_business_platform = true;
    using dependencies = type_list<ai_module>;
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
};

} // namespace cnetboot::bootstrap
