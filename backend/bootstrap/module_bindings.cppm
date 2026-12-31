export module cnetboot.bootstrap.module_bindings;

import std;
import cnetmod.application;
import cnetmod.protocol.http;
import cnetboot.framework.web.request_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.saas.tenant_capsule;
export import cnetboot.framework.web.resource_engine;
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

/// A single route declaration runs against either a live container or the
/// contract exporter. Do not retain the builder beyond bind().
class module_builder
{
    using schema = cnetboot::framework::web::openapi_builder;
    using container = cnetmod::application::component_container;
    using composition = cnetmod::application::composition_context;
    const container* components_{};
    composition* runtime_{};
public:
    cnetmod::http::router& routes;
    std::shared_ptr<schema> openapi;

    explicit module_builder(const offline_contract_context& ctx)
        : routes{ctx.routes}, openapi{ctx.openapi} {}
    module_builder(cnetmod::http::router& router, std::shared_ptr<schema> api, const container& di)
        : components_{&di}, routes{router}, openapi{std::move(api)} {}
    explicit module_builder(composition& ctx)
        : module_builder(ctx.routes, ctx.components.shared<schema>(), ctx.components)
    {
        runtime_ = &ctx;
    }

    auto mode() const noexcept -> cnetboot::framework::web::route_mode
    {
        using enum cnetboot::framework::web::route_mode;
        return components_ ? live : contract;
    }

    template<class T>
    auto shared() const -> std::shared_ptr<T>
    {
        return components_ ? components_->shared<T>() : nullptr;
    }

    template<class Factory>
    auto runtime_dependencies(Factory make) const -> std::invoke_result_t<Factory, composition&>
    {
        if (!components_) return {};
        if (!runtime_) throw std::logic_error{"Module requires an application runtime"};
        return std::invoke(std::move(make), *runtime_);
    }

    template<class Make>
    auto request_factory(Make make) const
    {
        using factory = std::invoke_result_t<Make, const container&>;
        using resolver = cnetboot::framework::web::request_factory<factory>;
        if (!components_) return resolver{nullptr};
        return resolver{std::make_shared<factory>(make(*components_))};
    }

    template<class Resolver>
    auto scoped(Resolver resolve) const -> Resolver
    {
        if (!components_) return Resolver::offline();
        resolve.validate();
        return resolve;
    }

    template<class T>
    auto service() const -> cnetboot::framework::web::service_api<T>
    {
        using api = cnetboot::framework::web::service_api<T>;
        if (!components_) return api::offline(routes, openapi);
        return api{{routes, openapi, shared<cnetboot::framework::saas::tenant_capsule_store>()}, shared<T>()};
    }
};

/// Live startup may prepare jobs and middleware. Only bind runs offline.
template<class Derived>
class binding_module : public cnetboot_module
{
public:
    void bind_services(module_builder& builder) const
    {
        const auto& derived = static_cast<const Derived&>(*this);
        if constexpr (requires { derived.bind(builder); })
            derived.bind(builder);
        else
        {
            auto routes = builder.service<typename Derived::service_type>();
            derived.bind(routes);
        }
    }

    auto compose(cnetmod::application::composition_context& ctx)
        -> std::expected<void, std::string> final
    {
        try
        {
            auto& derived = static_cast<Derived&>(*this);
            if constexpr (requires { derived.prepare(ctx); })
            {
                if (auto ready = derived.prepare(ctx); !ready) return ready;
            }
            module_builder builder{ctx};
            bind_services(builder);
            return {};
        }
        catch (const std::exception& error)
        {
            return std::unexpected{std::format("{}: {}", name(), error.what())};
        }
    }

    void declare_offline_contract(const offline_contract_context& ctx) const final
    {
        module_builder builder{ctx};
        bind_services(builder);
    }
};

template<class Service, class... Dependencies>
struct inject
{
    static void install(cnetmod::application::component_collection& components)
    {
        default_service<Service, Dependencies...>(components);
    }
};

namespace detail {
template<class T>
struct registration : inject<T> {};
template<class T, class... Dependencies>
struct registration<inject<T, Dependencies...>> : inject<T, Dependencies...> {};
} // namespace detail

/// The service list supplies default factories. Explicit host overrides win.
template<class Derived, class... Services>
class module : public binding_module<Derived>
{
public:
    auto name() const -> std::string_view override { return Derived::module_name; }
    auto requirements() const -> std::vector<std::type_index> override
    {
        if constexpr (requires { typename Derived::dependencies; })
            return module_types(typename Derived::dependencies{});
        else return {};
    }

    static void install(cnetmod::application::component_collection& components)
    {
        (detail::registration<Services>::install(components), ...);
    }
    auto register_components(cnetmod::application::registration_context& ctx)
        -> std::expected<void, std::string> override
    {
        Derived::install(ctx.components);
        return {};
    }
};

template<class Derived, class Service, class... Dependencies>
class service_module : public module<Derived, inject<Service, Dependencies...>>
{
public:
    using service_type = Service;
};

} // namespace cnetboot::bootstrap
