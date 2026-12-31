export module cnetboot.framework.web.service_action;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.query;
import cnetboot.framework.web.wire;

export namespace cnetboot::framework::web::detail {

// Controllers can bind a service member directly or supply a free adapter
// with the service as its first argument when a projection is needed.
template <class Method>
struct action_signature;

template <class Result, class... Args>
struct action_arguments
{
    using result = Result;
    static constexpr auto count = sizeof...(Args);
    template <std::size_t I>
    using argument = std::tuple_element_t<
        (I < count ? I : count),
        std::tuple<std::remove_cvref_t<Args>..., wire::empty_request>>;
};

template <class R, class T, class... A>
struct action_signature<R (T::*)(A...)> : action_arguments<R, A...>
{};
template <class R, class T, class... A>
struct action_signature<R (T::*)(A...) const> : action_arguments<R, A...>
{};
template <class R, class T, class... A>
struct action_signature<R (*)(T&, A...)> : action_arguments<R, A...>
{};

template <auto Method>
struct action_signature<std::integral_constant<decltype(Method), Method>>
    : action_signature<decltype(Method)>
{};

template <class T>
inline constexpr bool is_singleton_service = false;

template <class Service>
struct singleton_service
{
    std::shared_ptr<Service> owner;

    // api_router retains the handler until the awaited service call completes.
    auto operator()(const cnetmod::http::request_context&) const noexcept
        -> std::expected<Service*, cnetboot::framework::error::error_code>
    {
        if (!owner)
            return std::unexpected{cnetboot::framework::error::error_code::upstream_unavailable};
        return owner.get();
    }
};

template <class Service>
inline constexpr bool is_singleton_service<singleton_service<Service>> = true;

struct scalar_argument
{
    std::string name;
    bool query_field{};

    static auto from(const api_route_spec& spec) -> scalar_argument
    {
        const auto start = spec.path.find("/:");
        if (start != std::string::npos)
        {
            const auto end = spec.path.find('/', start + 2);
            if (end != start + 2 && spec.path.find("/:", start + 2) == std::string::npos)
                return {spec.path.substr(start + 2, end - start - 2)};
        }
        else if (spec.parameters.size() == 1 && spec.parameters.front().in == "query" &&
            spec.parameters.front().required)
            return {spec.parameters.front().name, true};
        throw std::invalid_argument{
            "Expected one path parameter or one required query field on " + spec.path
        };
    }
};

// Keep scope, resolved service and decoded query storage alive through co_await.
template <class Method, class Provider, bool BodyAllowed>
class service_action
{
    using signature = action_signature<Method>;
    using result = typename signature::result;
    using request = cnetmod::http::request_context;
    using tenant = cnetboot::framework::saas::tenant_scope;
    using error = cnetboot::framework::error::error_code;
    template <std::size_t I>
    using arg = typename signature::template argument<I>;
    static constexpr bool needs_scope = std::same_as<arg<0>, tenant>;
    static constexpr bool needs_request = std::same_as<arg<0>, request>;
    static constexpr std::size_t offset = needs_scope || needs_request;
    using key = arg<offset>;
    static constexpr bool has_key = (!BodyAllowed || signature::count > offset + 1) &&
        (std::same_as<key, std::string_view> || std::integral<key>);
    static constexpr std::size_t prefix = offset + has_key;
    static_assert(signature::count <= prefix + 1, "Expected a single request DTO");

    [[no_unique_address]] Method method_;
    Provider provider_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    scalar_argument scalar_;

public:
    using body = arg<prefix>;

    service_action(const api_router& api, const api_route_spec& spec, Method method, Provider provider)
        : method_{method},
          provider_{std::move(provider)}
    {
        if constexpr (std::is_empty_v<Method>)
            static_assert(Method::value != nullptr, "Missing service method");
        else if (!method_)
            throw std::invalid_argument{"Missing service method"};
        if constexpr (needs_scope)
            capsules_ = api.capsules();
        if constexpr (has_key)
            scalar_ = scalar_argument::from(spec);
    }

    auto operator()(request& req, const body& input) const -> result
    {
        // A singleton and the request DTO already belong to the enclosing
        // dispatch. Return the original task without another coroutine frame.
        if constexpr (is_singleton_service<Provider> && !needs_scope && !has_key)
        {
            if (!provider_.owner)
                return unavailable();
            if constexpr (needs_request)
                return invoke(*provider_.owner, input, req);
            else
                return invoke(*provider_.owner, input);
        }
        else
            return run(req, input);
    }

private:
    static auto unavailable() -> result
    {
        co_return std::unexpected{error::upstream_unavailable};
    }

    auto target() const noexcept
    {
        if constexpr (std::is_empty_v<Method>)
            return Method::value;
        else
            return method_;
    }

    template <class Service, class... Args>
    auto invoke(Service& service, const body& input, Args&... args) const -> result
    {
        if constexpr (signature::count == prefix)
            return std::invoke(target(), service, args...);
        else
            return std::invoke(target(), service, args..., input);
    }

    auto run(request& req, const body& input) const -> result
    {
        auto service = provider_(req);
        if (!service)
            co_return std::unexpected{service.error()};
        if (!*service)
            co_return std::unexpected{error::upstream_unavailable};

        std::optional<tenant> scope;
        if constexpr (needs_scope)
        {
            auto issued = api_router::extract_scope(req, capsules_.get());
            if (!issued)
                co_return std::unexpected{issued.error()};
            scope.emplace(std::move(*issued));
        }

        auto dispatch = [&](auto&... keys) -> result {
            if constexpr (needs_scope)
                return invoke(**service, input, *scope, keys...);
            else if constexpr (needs_request)
                return invoke(**service, input, req, keys...);
            else
                return invoke(**service, input, keys...);
        };
        if constexpr (!has_key)
            co_return co_await dispatch();
        else
        {
            std::optional<std::string> decoded;
            if (scalar_.query_field)
                decoded = query::value(route_query(req), scalar_.name);
            std::string_view value = scalar_.query_field
                ? (decoded ? std::string_view{*decoded} : std::string_view{})
                : route_parameter(req, scalar_.name);
            if (value.empty())
                co_return std::unexpected{error::request_invalid_argument};
            if constexpr (std::integral<key>)
            {
                auto id = query::path_id_as<key>(value);
                if (!id)
                    co_return std::unexpected{error::request_invalid_argument};
                co_return co_await dispatch(*id);
            }
            else
                co_return co_await dispatch(value);
        }
    }
};

} // namespace cnetboot::framework::web::detail
