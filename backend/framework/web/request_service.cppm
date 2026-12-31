export module cnetboot.framework.web.request_service;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;

export namespace cnetboot::framework::web {

// Keep a concrete factory type through controller registration. Only the
// immutable factory is shared. Each invocation owns its own service handle.
template<class Factory>
class request_factory
{
    using request = cnetmod::http::request_context;
    using error = cnetboot::framework::error::error_code;
    std::shared_ptr<const Factory> factory_;
public:
    explicit request_factory(std::shared_ptr<const Factory> factory)
        : factory_{std::move(factory)} {}

    auto operator()(const request& req) const -> std::invoke_result_t<const Factory&, const request&>
    {
        if (!factory_) return std::unexpected{error::upstream_unavailable};
        auto service = (*factory_)(req);
        if (service && !*service) return std::unexpected{error::upstream_unavailable};
        return service;
    }
};

// Preserve the resolver's ownership model. A request can own a unique service
// or share a service provided by the host. Contract export needs neither.
template<class Handle>
class request_service
{
    using request = cnetmod::http::request_context;
    using error = cnetboot::framework::error::error_code;
    using result = std::expected<Handle, error>;
    std::function<result(const request&)> resolve_;
    bool contract_{};
public:
    request_service() = default;

    template<class Factory>
        requires (!std::same_as<std::remove_cvref_t<Factory>, request_service> &&
            std::is_invocable_r_v<result, Factory&, const request&>)
    request_service(Factory&& factory) : resolve_{std::forward<Factory>(factory)} {}

    static auto offline() -> request_service
    {
        request_service resolver;
        resolver.contract_ = true;
        return resolver;
    }

    void validate() const
    {
        if (!resolve_ && !contract_) throw std::invalid_argument{"Missing request service resolver"};
    }

    auto operator()(const request& req) const -> result
    {
        if (!resolve_) return std::unexpected{error::upstream_unavailable};
        auto service = resolve_(req);
        if (service && !*service) return std::unexpected{error::upstream_unavailable};
        return service;
    }
};

} // namespace cnetboot::framework::web
