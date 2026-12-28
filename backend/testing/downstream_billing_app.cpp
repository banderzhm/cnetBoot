import std;
import cnetboot.bootstrap.kernel;
import cnetboot.bootstrap.tenant;
import cnetboot.bootstrap.billing;
import cnetboot.bootstrap.static_application;
import cnetboot.framework.saas.tenant_capsule;

/**
 * @brief Real downstream static-plugin consumer test.
 *
 * Linked via cnetboot_application(... MODULES tenant billing) WITHOUT linking
 * identity_bootstrap, ai_bootstrap, or chat_bootstrap. Proves compile-time
 * dependency resolution, selective per-module bootstrap linking, and runtime
 * catalog instantiation all work end-to-end.
 */
auto main() -> int
{
    using catalog = cnetboot::bootstrap::static_module_catalog<
        cnetboot::bootstrap::platform_module,
        cnetboot::bootstrap::tenant_module,
        cnetboot::bootstrap::billing_module>;

    auto modules = catalog::build();
    if (modules.size() != 3U)
    {
        std::println("FAIL: expected 3 modules in pruned downstream catalog, got {}", modules.size());
        return 1;
    }

    if (modules[0]->name() != "platform" ||
        modules[1]->name() != "tenant" ||
        modules[2]->name() != "billing")
    {
        std::println("FAIL: unexpected module order: {}, {}, {}",
            modules[0]->name(), modules[1]->name(), modules[2]->name());
        return 1;
    }

    // Verify tenant_capsule_store::replace_all monotonic version guard:
    // a stale batch snapshot (version=2) must NOT overwrite a newer put() (version=3).
    cnetboot::framework::saas::tenant_capsule_store store;
    store.put(cnetboot::framework::saas::tenant_capsule{
        .tenant_id = "t-race",
        .plan = "pro",
        .version = 3,
        .allow_thinking = true,
    });
    store.replace_all({
        cnetboot::framework::saas::tenant_capsule{
            .tenant_id = "t-race",
            .plan = "free",
            .version = 2,
            .allow_thinking = false,
        },
        cnetboot::framework::saas::tenant_capsule{
            .tenant_id = "t-fresh",
            .plan = "enterprise",
            .version = 5,
            .allow_thinking = true,
        },
    });

    const auto raced = store.find("t-race");
    if (!raced || raced->version != 3 || raced->plan != "pro")
    {
        std::println("FAIL: monotonic version guard failed for t-race");
        return 1;
    }
    const auto fresh = store.find("t-fresh");
    if (!fresh || fresh->version != 5 || fresh->plan != "enterprise")
    {
        std::println("FAIL: expected t-fresh to be present after replace_all");
        return 1;
    }

    std::println("cnetboot_downstream_billing_app_test: PASS (3 pruned modules, monotonic COW guard)");
    return 0;
}
