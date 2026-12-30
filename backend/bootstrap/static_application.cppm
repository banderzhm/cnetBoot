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
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.bootstrap.kernel;

export namespace cnetboot::bootstrap {

template <typename... Ts>
struct type_list {};

/// Declarative alias for module dependency lists:
///   using dependencies = cnetboot::bootstrap::requires_modules<tenant_module>;
template <typename... Ts>
using requires_modules = type_list<Ts...>;

template<class... Types>
auto module_types(type_list<Types...>) -> std::vector<std::type_index>
{
    return {std::type_index{typeid(Types)}...};
}

// One binding declaration for both live DI services and offline DTO metadata.
template<class Service>
class service_routes
{
    cnetboot::framework::web::api_router api_;
    std::shared_ptr<Service> service_;
public:
    service_routes(cnetboot::framework::web::api_router api, std::shared_ptr<Service> service)
        : api_{std::move(api)}, service_{std::move(service)} {}

    using spec_type = cnetboot::framework::web::api_route_spec;

private:
    template<class Method>
    auto capture(Method method) const
    {
        if (!method) throw std::invalid_argument("Missing service method");
        return [service = service_, method](auto&&... args)
            -> std::invoke_result_t<Method, Service&, decltype(args)...> {
            if (!service) throw std::logic_error("Cannot invoke an offline service");
            return std::invoke(method, *service, std::forward<decltype(args)>(args)...);
        };
    }
public:
    template<class Result, class Argument>
    void post(spec_type spec, Result (Service::*method)(Argument))
    {
        api_.template post_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
    }

    template<class Result, class Argument>
    void put(spec_type spec, Result (Service::*method)(Argument))
    {
        api_.template put_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
    }

    template<class Result, class Argument>
    void patch(spec_type spec, Result (Service::*method)(Argument))
    {
        api_.template patch_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
    }

    template<class Result>
    void get(spec_type spec, Result (Service::*method)())
    {
        api_.get_json(std::move(spec), capture(method));
    }

    template<class Result>
    void del(spec_type spec, Result (Service::*method)())
    {
        api_.del_json(std::move(spec), capture(method));
    }
};

template<class Derived, class Service, class... Dependencies>
class service_module : public cnetboot_module
{
public:
    auto name() const -> std::string_view override { return Derived::module_name; }

    auto requirements() const -> std::vector<std::type_index> override
    {
        if constexpr (requires { typename Derived::dependencies; })
            return module_types(typename Derived::dependencies{});
        else
            return {};
    }

    using service_type = Service;
    static void install(cnetmod::application::component_collection& components)
    {
        default_service<Service, Dependencies...>(components);
    }

    auto register_components(cnetmod::application::registration_context& ctx)
        -> std::expected<void, std::string> override
    {
        install(ctx.components);
        return {};
    }

    auto compose(cnetmod::application::composition_context& ctx)
        -> std::expected<void, std::string> override
    {
        auto instance = ctx.components.shared<Service>();
        if (!instance) return std::unexpected{std::format("Missing service in {}", name())};
        service_routes<Service> routes{{ctx.routes,
            ctx.components.shared<cnetboot::framework::web::openapi_builder>()}, std::move(instance)};
        Derived::bind(routes);
        return {};
    }

    void declare_offline_contract(const offline_contract_context& ctx) const override
    {
        service_routes<Service> routes{{ctx.routes, ctx.openapi}, {}};
        Derived::bind(routes);
    }
};

template <typename T>
inline constexpr bool is_type_list_v = false;

template <typename... Ts>
inline constexpr bool is_type_list_v<type_list<Ts...>> = true;

template <typename T, typename... Pack>
inline constexpr bool contains_type_v = (std::is_same_v<T, Pack> || ...);

template <typename... Ts>
struct has_duplicate_types : std::false_type {};

template <typename Head, typename... Tail>
struct has_duplicate_types<Head, Tail...>
    : std::bool_constant<contains_type_v<Head, Tail...> || has_duplicate_types<Tail...>::value> {};

template <typename... Ts>
inline constexpr bool has_duplicate_types_v = has_duplicate_types<Ts...>::value;

template <typename T>
concept has_module_dependencies = requires {
    typename T::dependencies;
};

template<class Module, bool = has_module_dependencies<Module>>
struct declared_dependencies { using type = type_list<>; };
template<class Module>
struct declared_dependencies<Module, true> { using type = typename Module::dependencies; };
template<class Module>
using declared_dependencies_t = typename declared_dependencies<Module>::type;

template <typename Module>
consteval auto module_dependency_declaration_valid() noexcept -> bool
{
    if constexpr (has_module_dependencies<Module>)
        return is_type_list_v<typename Module::dependencies>;
    else
        return true;
}

template <typename DepList, typename... EffectiveModules>
struct dependencies_satisfied : std::false_type {};

template <typename... Deps, typename... EffectiveModules>
struct dependencies_satisfied<type_list<Deps...>, EffectiveModules...>
    : std::bool_constant<(contains_type_v<Deps, EffectiveModules...> && ...)> {};

template <typename Module, typename... EffectiveModules>
consteval auto module_dependencies_ok() noexcept -> bool
{
    if constexpr (has_module_dependencies<Module>)
    {
        if constexpr (!is_type_list_v<typename Module::dependencies>)
            return false;
        else
            return dependencies_satisfied<typename Module::dependencies, EffectiveModules...>::value;
    }
    else
    {
        return true;
    }
}

template <typename... Modules>
struct effective_module_list_builder
{
    using type = std::conditional_t<
        contains_type_v<platform_module, Modules...>,
        type_list<Modules...>,
        type_list<platform_module, Modules...>>;
};

template <typename... Modules>
using effective_module_list_t = typename effective_module_list_builder<Modules...>::type;

template <typename List>
struct list_dependencies_satisfied;

template <typename... EffectiveModules>
struct list_dependencies_satisfied<type_list<EffectiveModules...>>
    : std::bool_constant<(module_dependencies_ok<EffectiveModules, EffectiveModules...>() && ...)> {};

template <typename... Modules>
inline constexpr bool all_module_dependencies_satisfied_v =
    list_dependencies_satisfied<effective_module_list_t<Modules...>>::value;

namespace detail {

template <typename Module, typename Candidate>
consteval auto module_depends_on() noexcept -> bool
{
    if constexpr (has_module_dependencies<Module>)
    {
        if constexpr (is_type_list_v<typename Module::dependencies>)
        {
            return []<typename... Deps>(type_list<Deps...>) consteval noexcept -> bool
            {
                return contains_type_v<Candidate, Deps...>;
            }(typename Module::dependencies{});
        }
        else
        {
            return false;
        }
    }
    else
    {
        return false;
    }
}

template <std::size_t N>
struct topo_sort_result
{
    bool acyclic = true;
    std::array<std::size_t, N> order{};
};

template <typename... EffectiveModules>
consteval auto compute_topological_order(type_list<EffectiveModules...>) noexcept
    -> topo_sort_result<sizeof...(EffectiveModules)>
{
    constexpr std::size_t N = sizeof...(EffectiveModules);
    topo_sort_result<N> result{};
    if constexpr (N == 0)
        return result;

    // dep[i][j] == true means module i directly depends on module j.
    std::array<std::array<bool, N>, N> dep{};
    std::array<std::size_t, N> in_degree{};

    const auto fill_row = [&]<std::size_t I, typename ModI>()
    {
        [&]<std::size_t... Js>(std::index_sequence<Js...>)
        {
            (([&]
            {
                using ModJ = std::tuple_element_t<Js, std::tuple<EffectiveModules...>>;
                if constexpr (module_depends_on<ModI, ModJ>() ||
                    (std::same_as<ModJ, platform_module> && !std::same_as<ModI, platform_module>))
                {
                    dep[I][Js] = true;
                    ++in_degree[I];
                }
            }()), ...);
        }(std::make_index_sequence<N>{});
    };

    [&]<std::size_t... Is>(std::index_sequence<Is...>)
    {
        (fill_row.template operator()<Is, std::tuple_element_t<Is, std::tuple<EffectiveModules...>>>(), ...);
    }(std::make_index_sequence<N>{});

    // Kahn's algorithm: pick the earliest ready node in declaration order for
    // deterministic, stable initialization ordering.
    std::array<bool, N> emitted{};
    std::size_t out_count = 0;
    while (out_count < N)
    {
        std::size_t next = N;
        for (std::size_t i = 0; i < N; ++i)
        {
            if (!emitted[i] && in_degree[i] == 0)
            {
                next = i;
                break;
            }
        }
        if (next == N)
        {
            result.acyclic = false;
            return result;
        }
        emitted[next] = true;
        result.order[out_count++] = next;
        for (std::size_t i = 0; i < N; ++i)
        {
            if (!emitted[i] && dep[i][next])
                --in_degree[i];
        }
    }
    return result;
}

template<class T>
consteval auto needs_business_platform() -> bool
{
    if constexpr (requires { T::needs_business_platform; }) return T::needs_business_platform;
    return false;
}

template <typename Target, bool AutoInjectedPlatform>
auto make_module_instance() -> std::shared_ptr<cnetboot_module>
{
    if constexpr (std::is_same_v<Target, platform_module> && AutoInjectedPlatform)
        return std::make_shared<platform_module>(true);
    else
        return std::make_shared<Target>();
}

template <bool AutoInjectedPlatform, typename... EffectiveModules, std::size_t... OrderIdx>
auto build_ordered_catalog(
    type_list<EffectiveModules...>,
    const std::array<std::size_t, sizeof...(EffectiveModules)>& order,
    std::index_sequence<OrderIdx...>) -> std::vector<std::shared_ptr<cnetboot_module>>
{
    constexpr std::size_t N = sizeof...(EffectiveModules);
    using FactoryFn = std::shared_ptr<cnetboot_module>(*)();
    constexpr std::array<FactoryFn, N> factories = {
        &make_module_instance<EffectiveModules, AutoInjectedPlatform>...
    };
    std::vector<std::shared_ptr<cnetboot_module>> catalog;
    catalog.reserve(N);
    (catalog.push_back(factories[order[OrderIdx]]()), ...);
    return catalog;
}

} // namespace detail

/**
 * @brief Declarative compile-time module catalog with full DAG validation.
 *
 * Enforces at compile time:
 *   1. Every entry derives from cnetboot_module.
 *   2. No duplicate module registrations.
 *   3. Every `using dependencies = ...;` declaration is a `type_list<...>`.
 *   4. All declared dependencies exist (including auto-injected platform_module).
 *   5. No self-dependency or cyclic dependency graph.
 *   6. Deterministic Kahn topological initialization order.
 */
template <typename... Modules>
class static_module_catalog
{
    using effective_list = effective_module_list_t<Modules...>;
    static constexpr bool auto_injected_platform = !contains_type_v<platform_module, Modules...> &&
        !(detail::needs_business_platform<Modules>() || ...);
    static constexpr auto topo_result = detail::compute_topological_order(effective_list{});

    static_assert((std::derived_from<Modules, cnetboot_module> && ...),
        "Every type in static_module_catalog must derive from cnetboot_module");
    static_assert(!has_duplicate_types_v<Modules...>,
        "Duplicate module registration detected in static_module_catalog");
    static_assert((module_dependency_declaration_valid<Modules>() && ...),
        "Module `using dependencies = ...;` must be declared as type_list<...> / requires_modules<...>");
    static_assert(all_module_dependencies_satisfied_v<Modules...>,
        "Missing required module dependency declared via `using dependencies = type_list<...>;`");
    static_assert(topo_result.acyclic,
        "Cyclic module dependency detected in static_module_catalog");

public:
    static constexpr std::size_t module_count = sizeof...(Modules);
    static constexpr std::size_t effective_module_count = topo_result.order.size();
    static constexpr auto topological_order = topo_result.order;

    [[nodiscard]] static auto build() -> std::vector<std::shared_ptr<cnetboot_module>>
    {
        return detail::build_ordered_catalog<auto_injected_platform>(
            effective_list{},
            topo_result.order,
            std::make_index_sequence<effective_module_count>{});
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
