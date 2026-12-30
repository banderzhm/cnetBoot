export module cnetboot.bootstrap.modules;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.static_application;
#ifndef CNETBOOT_KERNEL_CATALOG
export import cnetboot.bootstrap.tenant;
export import cnetboot.bootstrap.billing;
export import cnetboot.bootstrap.identity;
#ifndef CNETBOOT_SAAS_CATALOG
export import cnetboot.bootstrap.ai;
export import cnetboot.bootstrap.chat;
#endif
#endif

import std;
import cnetmod.application;

export namespace cnetboot::bootstrap {

/// Single source of truth for all registered cnetBoot modules.
/// Used identically by `serve`, `doctor`, and `export-artifacts`.
[[nodiscard]] inline auto make_module_catalog()
    -> std::vector<std::shared_ptr<cnetboot_module>>
{
#ifdef CNETBOOT_KERNEL_CATALOG
    return {std::make_shared<platform_module>(true)};
#else
    return static_module_catalog<
        platform_module,
        tenant_module,
        billing_module,
        identity_module
#ifndef CNETBOOT_SAAS_CATALOG
        , ai_module, chat_module
#endif
        >::build();
#endif
}

inline void register_all_modules(cnetmod::application::application_builder& builder)
{
    register_modules(builder, make_module_catalog());
}

} // namespace cnetboot::bootstrap
