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
struct type_list
{};

/// Declarative alias for module dependency lists:
///   using dependencies = cnetboot::bootstrap::requires_modules<tenant_module>;
template <typename... Ts>
using requires_modules = type_list<Ts...>;

template <class... Types>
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
    cnetmod::http::router& routes_;
    std::shared_ptr<schema> openapi_;

    auto router() const -> cnetboot::framework::web::api_router
    {
        using capsules = cnetboot::framework::saas::tenant_capsule_store;
        return {routes_, openapi_, components_ ? components_->shared<capsules>() : nullptr};
    }

public:
    explicit module_builder(const offline_contract_context& ctx)
        : routes_{ctx.routes},
          openapi_{ctx.openapi}
    {}
    module_builder(cnetmod::http::router& routes, std::shared_ptr<schema> api, const container& di)
        : components_{&di},
          routes_{routes},
          openapi_{std::move(api)}
    {}
    explicit module_builder(composition& ctx)
        : module_builder(ctx.routes, ctx.components.shared<schema>(), ctx.components)
    {}

    template <class T>
    auto options(std::string_view section) const -> std::shared_ptr<const T>
    {
        if (!components_)
            return {};
        return components_->get<cnetmod::application::options_monitor<T>>(section).current();
    }

    template <class T>
    auto service() const -> cnetboot::framework::web::service_api<T>
    {
        using api = cnetboot::framework::web::service_api<T>;
        if (!components_)
            return api::offline(routes_, openapi_);
        return api{router(), components_->shared<T>()};
    }

    template <class T, class Make>
    auto scoped_service(Make make) const
    {
        using api = cnetboot::framework::web::service_api<T>;
        using factory = std::invoke_result_t<Make, const container&>;
        using resolver = cnetboot::framework::web::request_factory<factory>;
        if (!components_)
            return api::scoped(router(), resolver::offline());
        return api::scoped(router(), resolver{std::make_shared<factory>(make(*components_))});
    }
};

template <class Service, class... Dependencies>
struct inject
{
    static void install(cnetmod::application::component_collection& components)
    {
        default_service<Service, Dependencies...>(components);
    }
};

namespace detail {
template <class T>
struct registration : inject<T>
{};
template <class T, class... Dependencies>
struct registration<inject<T, Dependencies...>> : inject<T, Dependencies...>
{};
} // namespace detail

/// The service list supplies default factories. Explicit host overrides win.
template <class Derived, class... Services>
class module : public cnetboot_module
{
public:
    auto name() const -> std::string_view final
    {
        return Derived::module_name;
    }
    auto requirements() const -> std::vector<std::type_index> final
    {
        if constexpr (requires { typename Derived::dependencies; })
            return module_types(typename Derived::dependencies{});
        else
            return {};
    }

    static void install(cnetmod::application::component_collection& components)
    {
        (detail::registration<Services>::install(components), ...);
    }
    auto register_components(cnetmod::application::registration_context& ctx)
        -> std::expected<void, std::string> final
    {
        if constexpr (requires { Derived::configure_components(ctx); })
        {
            if (auto configured = Derived::configure_components(ctx); !configured)
                return configured;
        }
        install(ctx.components);
        return {};
    }

    auto compose(cnetmod::application::composition_context& ctx) -> std::expected<void, std::string> final
    {
        try
        {
            auto& derived = static_cast<Derived&>(*this);
            if constexpr (requires { derived.prepare(ctx); })
            {
                if (auto ready = derived.prepare(ctx); !ready)
                    return ready;
            }
            module_builder builder{ctx};
            Derived::bind(builder);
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
        Derived::bind(builder);
    }
};

} // namespace cnetboot::bootstrap
