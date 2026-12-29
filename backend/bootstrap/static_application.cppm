/**
 * @brief Compile-time static plugin composition for cnetBoot applications.
 *
 * Validates module dependency declarations (`using dependencies = type_list<...>;`)
 * at compile time via static_assert, keeping startup assembly zero-boilerplate
 * and request paths free of runtime plugin overhead.
 */
export module cnetboot.bootstrap.static_application;

import std;
import cnetmod.application;
import cnetboot.bootstrap.kernel;

export namespace cnetboot::bootstrap {

template <typename... Ts>
struct type_list {};

template <typename T, typename... Pack>
inline constexpr bool contains_type_v = (std::is_same_v<T, Pack> || ...);

template <typename T>
concept has_module_dependencies = requires {
    typename T::dependencies;
};

template <typename DepList, typename... SelectedModules>
struct dependencies_satisfied : std::true_type {};

template <typename... Deps, typename... SelectedModules>
struct dependencies_satisfied<type_list<Deps...>, SelectedModules...>
    : std::bool_constant<(contains_type_v<Deps, SelectedModules...> && ...)> {};

template <typename Module, typename... SelectedModules>
consteval auto module_dependencies_ok() noexcept -> bool
{
    if constexpr (has_module_dependencies<Module>)
        return dependencies_satisfied<typename Module::dependencies, SelectedModules...>::value;
    else
        return true;
}

template <typename... Modules>
inline constexpr bool all_module_dependencies_satisfied_v =
    (module_dependencies_ok<Modules, Modules...>() && ...);

/**
 * @brief Declarative compile-time module catalog.
 *
 * Example:
 *   auto catalog = cnetboot::bootstrap::static_module_catalog<
 *       platform_module, tenant_module, billing_module>::build();
 */
template <typename... Modules>
class static_module_catalog
{
    static_assert((std::derived_from<Modules, cnetboot_module> && ...),
        "Every type in static_module_catalog must derive from cnetboot_module");
    static_assert(all_module_dependencies_satisfied_v<Modules...>,
        "Missing required module dependency declared via `using dependencies = type_list<...>;`");

public:
    static constexpr std::size_t module_count = sizeof...(Modules);

    [[nodiscard]] static auto build() -> std::vector<std::shared_ptr<cnetboot_module>>
    {
        std::vector<std::shared_ptr<cnetboot_module>> catalog;
        catalog.reserve(sizeof...(Modules) + (contains_type_v<platform_module, Modules...> ? 0 : 1));
        if constexpr (!contains_type_v<platform_module, Modules...>)
            catalog.push_back(std::make_shared<platform_module>(true));
        (catalog.push_back(std::make_shared<Modules>()), ...);
        return catalog;
    }

    static void register_into(cnetmod::application::application_builder& builder)
    {
        register_modules(builder, build());
    }
};

/**
 * @brief Runs a kernel-only cnetBoot host assembled from compile-time static modules.
 *
 * Consumers linking only cnetboot::kernel_bootstrap can launch a full production
 * application without pulling in any built-in SaaS business modules.
 */
template <typename... Modules>
[[nodiscard]] auto run_static_application(
    std::string configuration_file,
    std::string_view app_name = "cnetboot") -> int
{
    auto builder = cnetmod::application::application_builder{std::string{app_name}}
                       .configuration_file(std::move(configuration_file))
                       .enable_auto_configuration();
    static_module_catalog<Modules...>::register_into(builder);
    auto app = builder.build();
    if (!app)
    {
        std::println(std::cerr, "{}: failed to build application: {}",
            app_name, app.error().describe());
        return 1;
    }
    if (const auto started = app->run(); !started)
    {
        std::println(std::cerr, "{}: host exited with error: {}",
            app_name, started.error().message());
        return 1;
    }
    return 0;
}

} // namespace cnetboot::bootstrap
