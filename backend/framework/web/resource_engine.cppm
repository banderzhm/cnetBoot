export module cnetboot.framework.web.resource_engine;

export import cnetboot.framework.web.resource_builder;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.query;
import cnetboot.framework.web.service_action;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.wire;

export namespace cnetboot::framework::web {

namespace detail {

// A description or a permission must never rename an existing HTTP or RPC operation.
inline auto service_endpoint(std::string_view verb, api_route_spec spec) -> api_route_spec
{
    const std::string_view path = spec.path;
    if (!path.starts_with('/') || path.contains("//") || path.find_first_of("?#") != path.npos)
        throw std::invalid_argument{"Expected an absolute route path without a query or fragment"};
    if (spec.operation_id.empty())
    {
        spec.operation_id = verb;
        for (unsigned char c : path)
        {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
                spec.operation_id.push_back(static_cast<char>(c));
            else if (c == '/')
                spec.operation_id.push_back('_');
            else
                spec.operation_id += std::format("__{:02x}", c);
        }
    }
    if (spec.tag.empty())
    {
        auto segment = path.substr(1, path.find('/', 1) - 1);
        spec.tag = segment.empty() || segment.starts_with(':') || segment.starts_with('{') ? "Api"
                                                                                           : segment;
    }
    return spec;
}

inline auto service_endpoint(std::string_view verb, std::string_view path) -> api_route_spec
{
    if (path.size() < 2 || path.find_first_of(":{}") != path.npos)
        throw std::invalid_argument{"Use a static absolute path or supply api_route_spec"};
    return service_endpoint(verb, api_route_spec{.path = std::string{path}});
}

} // namespace detail

// Disambiguate overloaded tenant commands without specifying DTO and result types.
template <class Service, class Body, class Result>
consteval auto tenant_action(
    Result (Service::*method)(const cnetboot::framework::saas::tenant_scope&, const Body&) const)
{
    return method;
}

// One binding declaration for both live DI services and offline DTO metadata.
template <class Service, class Resolver = std::nullptr_t>
class service_api
{
    api_router api_;
    std::shared_ptr<Service> service_;
    Resolver resolve_{};
    explicit service_api(api_router api)
        : api_{std::move(api)}
    {}

public:
    service_api(api_router api, std::shared_ptr<Service> service)
        : api_{std::move(api)},
          service_{std::move(service)}
    {
        if (!service_)
            throw std::invalid_argument("Missing live service");
    }

    service_api(api_router api, Resolver resolver)
        requires(!std::same_as<Resolver, std::nullptr_t>)
        : api_{std::move(api)},
          resolve_{std::move(resolver)}
    {
        if constexpr (requires { resolve_.validate(); })
            resolve_.validate();
    }

    template <class Resolve>
    static auto scoped(api_router api, Resolve resolve)
    {
        return service_api<Service, Resolve>{std::move(api), std::move(resolve)};
    }

    static auto offline(cnetmod::http::router& routes, std::shared_ptr<openapi_builder> schema = {})
        -> service_api
    {
        return service_api{api_router{routes, std::move(schema)}};
    }

    // Transport-specific routes share the same router and service lifetime.
    auto router() noexcept -> api_router&
    {
        return api_;
    }
    auto instance() const noexcept -> const std::shared_ptr<Service>&
        requires std::same_as<Resolver, std::nullptr_t>
    {
        return service_;
    }
    auto resolver() const noexcept -> const Resolver&
        requires(!std::same_as<Resolver, std::nullptr_t>)
    {
        return resolve_;
    }

    auto crud() -> service_api&
        requires requires { typename Service::resource_spec; }
    {
        return crud<typename Service::resource_spec>();
    }

    template <class Spec, class Configure = std::identity>
    auto crud(Configure configure = {}) -> service_api&
    {
        if constexpr (std::same_as<Resolver, std::nullptr_t>)
            resource_builder<Spec, Service>::bind(api_, service_, configure);
        else
        {
            static_assert(std::same_as<Configure, std::identity>, "Scoped CRUD uses the resource policy");
            scoped_crud<Spec>(api_, resolve_);
        }
        return *this;
    }

    template <class Reply, class Project, class Route = api_route_spec>
    auto page(Route route, std::string filter, Project project) -> service_api&
    {
        auto spec = detail::service_endpoint("Get", std::move(route));
        page<Reply>(api_, std::move(spec), std::move(filter), provider(), std::move(project));
        return *this;
    }

    // Request-scoped services own their repository and principal for the
    // duration of each call. Only the resolver is retained by the router.
    template <class Reply, class Resolve, class Project>
    static void page(
        api_router& api,
        api_route_spec spec,
        std::string filter,
        Resolve resolve,
        Project project)
    {
        spec.parameters = {
            {.name = "page", .schema_type = "integer"},
            {.name = "page_size", .schema_type = "integer"},
            {.name = filter}
        };
        api.get_json(
            std::move(spec),
            [resolve = std::move(resolve), filter = std::move(filter), project](
                cnetmod::http::request_context& request) -> cnetmod::task<typed_api_result<Reply>> {
                auto service = resolve(request);
                if (!service)
                    co_return std::unexpected{service.error()};
                const auto raw = route_query(request);
                const auto value = query::value(raw, filter).value_or("");
                auto rows = co_await (*service)->page(query::page(raw), value);
                if (!rows)
                    co_return std::unexpected{rows.error()};
                co_return std::invoke(project, std::move(*rows));
            });
    }

    // Bind typed application commands when a resource cannot expose its
    // persistence entity directly. The adapter owns field and audit policy.
    template <class Spec, class Resolve>
    static void scoped_crud(api_router& api, Resolve resolve)
    {
        using request = cnetmod::http::request_context;
        using body = typename Spec::body;
        using item = typename Spec::item;
        using invalid = cnetboot::framework::error::error_code;
        auto route = [](std::string_view verb,
                         std::string_view permission,
                         std::string summary,
                         bool by_id = false) {
            auto op = std::string{verb} + Spec::name;
            if (verb == "list")
                op += "s";
            return api_route_spec{
                .path = std::string{Spec::path} + (by_id ? "/:id" : ""),
                .summary = std::move(summary),
                .operation_id = std::move(op),
                .tag = Spec::tag,
                .permission = std::string{Spec::permissions} + ":" + std::string{permission}
            };
        };
        api.template post_json<body>(
            route("create", "create", Spec::create_summary),
            [resolve](request& req, const body& input) -> cnetmod::task<typed_api_result<item>> {
                auto scope = resolve(req);
                if (!scope)
                    co_return std::unexpected{scope.error()};
                auto command = Spec::create(input);
                auto actor = Spec::actor(req);
                auto value = co_await std::invoke(Spec::insert, Spec::service(**scope), command, actor);
                if (!value)
                    co_return std::unexpected{value.error()};
                co_return Spec::project(*value);
            });
        auto list = route("list", "list", Spec::list_summary);
        list.parameters = {
            {.name = "page", .schema_type = "integer"},
            {.name = "page_size", .schema_type = "integer"},
            {.name = Spec::filter}
        };
        api.get_json(
            std::move(list),
            [resolve](request& req) -> cnetmod::task<typed_api_result<typename Spec::page>> {
                auto scope = resolve(req);
                if (!scope)
                    co_return std::unexpected{scope.error()};
                const auto raw = route_query(req);
                auto filter = Spec::query(query::page(raw), query::value(raw, Spec::filter).value_or(""));
                auto rows = co_await std::invoke(Spec::select, Spec::service(**scope), filter);
                if (!rows)
                    co_return std::unexpected{rows.error()};
                co_return Spec::project_page(*rows);
            });
        api.get_json(
            route("get", "list", Spec::read_summary, true),
            [resolve](request& req) -> cnetmod::task<typed_api_result<item>> {
                auto scope = resolve(req);
                if (!scope)
                    co_return std::unexpected{scope.error()};
                auto id = query::path_id(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{invalid::request_invalid_argument};
                auto value = co_await std::invoke(Spec::find, Spec::service(**scope), *id);
                if (!value)
                    co_return std::unexpected{value.error()};
                co_return Spec::project(*value);
            });
        api.template patch_json<body>(
            route("update", "update", Spec::update_summary, true),
            [resolve](request& req, const body& input) -> cnetmod::task<typed_api_result<item>> {
                auto scope = resolve(req);
                if (!scope)
                    co_return std::unexpected{scope.error()};
                auto id = query::path_id(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{invalid::request_invalid_argument};
                auto patch = Spec::patch(input);
                auto actor = Spec::actor(req);
                auto value = co_await std::invoke(Spec::update, Spec::service(**scope), *id, patch, actor);
                if (!value)
                    co_return std::unexpected{value.error()};
                co_return Spec::project(*value);
            });
        api.del_json(
            route("delete", "delete", Spec::delete_summary, true),
            [resolve](request& req) -> cnetmod::task<typed_api_result<void>> {
                auto scope = resolve(req);
                if (!scope)
                    co_return std::unexpected{scope.error()};
                auto id = query::path_id(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{invalid::request_invalid_argument};
                auto actor = Spec::actor(req);
                auto removed = co_await std::invoke(Spec::erase, Spec::service(**scope), *id, actor);
                if (!removed)
                    co_return std::unexpected{removed.error()};
                co_return {};
            });
    }

    using spec_type = api_route_spec;

private:
    auto provider() const
    {
        if constexpr (!std::same_as<Resolver, std::nullptr_t>)
            return resolve_;
        else
            return detail::singleton_service<Service>{service_};
    }

    template <bool BodyAllowed, class Method>
    auto mount(std::string_view verb, api_route_spec spec, Method method) -> service_api&
    {
        using action = detail::service_action<Method, decltype(provider()), BodyAllowed>;
        using body = typename action::body;
        static_assert(
            BodyAllowed || std::same_as<body, wire::empty_request>,
            "GET and DELETE cannot bind a body");
        action handler{api_, spec, method, provider()};
        api_.template bind_unary<body>(verb, std::move(spec), std::move(handler));
        return *this;
    }

public:
    template <auto Method, class Route = spec_type>
    auto get(Route route) -> service_api&
    {
        return get(std::move(route), std::integral_constant<decltype(Method), Method>{});
    }

    template <class Method, class Route = spec_type>
    auto get(Route route, Method method) -> service_api&
    {
        return mount<false>("GET", detail::service_endpoint("Get", std::move(route)), method);
    }

    // Select the DTO overload when a service also accepts a domain command.
    template <class Result, class Body, class Route = spec_type>
    auto post(
        Route route,
        Result (Service::*method)(const cnetboot::framework::saas::tenant_scope&, const Body&) const)
        -> service_api&
    {
        return mount<true>("POST", detail::service_endpoint("Post", std::move(route)), method);
    }

    template <auto Method, class Route = spec_type>
    auto post(Route route) -> service_api&
    {
        return post(std::move(route), std::integral_constant<decltype(Method), Method>{});
    }

    template <class Method, class Route = spec_type>
    auto post(Route route, Method method) -> service_api&
    {
        return mount<true>("POST", detail::service_endpoint("Post", std::move(route)), method);
    }

    template <auto Method, class Route = spec_type>
    auto put(Route route) -> service_api&
    {
        return put(std::move(route), std::integral_constant<decltype(Method), Method>{});
    }

    template <class Method, class Route = spec_type>
    auto put(Route route, Method method) -> service_api&
    {
        return mount<true>("PUT", detail::service_endpoint("Put", std::move(route)), method);
    }

    template <auto Method, class Route = spec_type>
    auto patch(Route route) -> service_api&
    {
        return patch(std::move(route), std::integral_constant<decltype(Method), Method>{});
    }

    template <class Method, class Route = spec_type>
    auto patch(Route route, Method method) -> service_api&
    {
        return mount<true>("PATCH", detail::service_endpoint("Patch", std::move(route)), method);
    }

    template <auto Method, class Route = spec_type>
    auto del(Route route) -> service_api&
    {
        return del(std::move(route), std::integral_constant<decltype(Method), Method>{});
    }

    template <class Method, class Route = spec_type>
    auto del(Route route, Method method) -> service_api&
    {
        return mount<false>("DELETE", detail::service_endpoint("Del", std::move(route)), method);
    }
};

} // namespace cnetboot::framework::web
