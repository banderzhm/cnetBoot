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
namespace boot = cnetboot::bootstrap;
struct left_node;
struct right_node
{
    using dependencies = boot::requires_modules<left_node>;
};
struct left_node
{
    using dependencies = boot::requires_modules<right_node>;
};
struct wrong_list
{
    using dependencies = std::tuple<left_node>;
};
struct root_user
{
    using dependencies = boot::requires_modules<boot::platform_module>;
};
static_assert(boot::all_module_dependencies_satisfied_v<root_user>);
static_assert(!boot::module_dependency_declaration_valid<wrong_list>());
static_assert(boot::has_duplicate_types_v<root_user, root_user>);
static_assert(!boot::detail::compute_topological_order(boot::type_list<left_node, right_node>{}).acyclic);

auto main() -> int
{
    using catalog = cnetboot::bootstrap::static_module_catalog<
        cnetboot::bootstrap::billing_module,
        cnetboot::bootstrap::tenant_module,
        cnetboot::bootstrap::platform_module>;

    auto implicit = boot::static_module_catalog<boot::billing_module, boot::tenant_module>::build();
    auto* root = dynamic_cast<boot::platform_module*>(implicit.front().get());
    if (!root || root->kernel_only())
        return 1;
    auto modules = catalog::build();
    if (modules.size() != 3U)
    {
        std::println("FAIL: expected 3 modules in pruned downstream catalog, got {}", modules.size());
        return 1;
    }

    if (modules[0]->name() != "platform" || modules[1]->name() != "tenant" ||
        modules[2]->name() != "billing")
    {
        std::println(
            "FAIL: unexpected module order: {}, {}, {}",
            modules[0]->name(),
            modules[1]->name(),
            modules[2]->name());
        return 1;
    }

    // Verify tenant_capsule_store::replace_all(batch, base_ver):
    // 1) A stale batch snapshot (version=2) must NOT overwrite a newer put() (version=3).
    // 2) A newly created tenant B inserted via put() AFTER base_ver must NOT be deleted
    //    when the stale batch snapshot is published.
    cnetboot::framework::saas::tenant_capsule_store store;
    const auto base_ver = store.snapshot_version();
    store.put(
        cnetboot::framework::saas::tenant_capsule{
            .tenant_id = "t-race",
            .plan = "pro",
            .version = 3,
            .allow_thinking = true,
        });
    store.put(
        cnetboot::framework::saas::tenant_capsule{
            .tenant_id = "t-newborn",
            .plan = "pro",
            .version = 1,
            .allow_thinking = true,
        });
    store.replace_all(
        {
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
        },
        base_ver);

    const auto raced = store.find("t-race");
    if (!raced || raced->version != 3 || raced->plan != "pro")
    {
        std::println("FAIL: monotonic version guard failed for t-race");
        return 1;
    }
    const auto newborn = store.find("t-newborn");
    if (!newborn || newborn->version != 1 || newborn->plan != "pro")
    {
        std::println("FAIL: newly created tenant t-newborn was dropped by stale batch snapshot");
        return 1;
    }
    const auto fresh = store.find("t-fresh");
    if (!fresh || fresh->version != 5 || fresh->plan != "enterprise")
    {
        std::println("FAIL: expected t-fresh to be present after replace_all");
        return 1;
    }

    // 3) Uncontended fast path: when base_ver == current_ver, stale entries are replaced in O(1).
    const auto clean_ver = store.snapshot_version();
    store.replace_all(
        {
            cnetboot::framework::saas::tenant_capsule{
                .tenant_id = "t-only",
                .plan = "starter",
                .version = 1,
            },
        },
        clean_ver);
    if (!store.find("t-only") || store.find("t-newborn") != nullptr)
    {
        std::println("FAIL: uncontended replace_all fast path did not swap cleanly");
        return 1;
    }

    std::println(
        "cnetboot_downstream_billing_app_test: PASS (3 pruned modules, COW fast-path & newborn guard)");
    return 0;
}
