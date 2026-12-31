export module cnetboot.framework.web.request_service;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;

export namespace cnetboot::framework::web {

// Keep a concrete factory type through controller registration. Only the
// immutable factory is shared. Each invocation owns its own service handle.
template <class Factory>
class request_factory
{
    using request = cnetmod::http::request_context;
    using error = cnetboot::framework::error::error_code;
    std::shared_ptr<const Factory> factory_;
    request_factory() = default;

public:
    explicit request_factory(std::shared_ptr<const Factory> factory)
        : factory_{std::move(factory)}
    {
        if (!factory_)
            throw std::invalid_argument{"Missing request service resolver"};
    }

    static auto offline() -> request_factory
    {
        return request_factory{};
    }

    auto operator()(const request& req) const -> std::invoke_result_t<const Factory&, const request&>
    {
        if (!factory_)
            return std::unexpected{error::upstream_unavailable};
        auto service = (*factory_)(req);
        if (service && !*service)
            return std::unexpected{error::upstream_unavailable};
        return service;
    }
};

} // namespace cnetboot::framework::web
