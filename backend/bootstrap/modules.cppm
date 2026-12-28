export module cnetboot.bootstrap.modules;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
export import cnetboot.bootstrap.tenant;
export import cnetboot.bootstrap.billing;
export import cnetboot.bootstrap.identity;
export import cnetboot.bootstrap.ai;
export import cnetboot.bootstrap.chat;

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

/// Single source of truth for all registered cnetBoot modules.
/// Used identically by `serve`, `doctor`, and `export-artifacts`.
[[nodiscard]] inline auto make_module_catalog()
    -> std::vector<std::shared_ptr<cnetboot_module>>
{
    return static_module_catalog<
        platform_module,
        tenant_module,
        billing_module,
        identity_module,
        ai_module,
        chat_module>::build();
}

inline void register_all_modules(cnetmod::application::application_builder& builder)
{
    register_modules(builder, make_module_catalog());
}

} // namespace cnetboot::bootstrap
