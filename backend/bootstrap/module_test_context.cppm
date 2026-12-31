/// Isolated service tests reuse the same container and HTTP router as production.
export module cnetboot.bootstrap.module_test_context;

import std;
import cnetmod.application;
import cnetmod.protocol.http;
import cnetboot.bootstrap.static_application;
import cnetboot.framework.web.api_router;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.test_client;
import cnetboot.framework.web.wire;

export namespace cnetboot::bootstrap {

template<class Module>
class module_test_context
{
    using Service = typename Module::service_type;
    std::unique_ptr<cnetmod::application::component_container> container_;
    cnetmod::http::router routes_;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> schema_;
public:
    explicit module_test_context(cnetmod::application::component_collection overrides = {})
        : schema_{std::make_shared<cnetboot::framework::web::openapi_builder>()}
    {
        Module::install(overrides);
        auto built = cnetmod::application::component_container::build(std::move(overrides));
        if (!built) throw std::runtime_error(built.error().describe());
        container_ = std::move(*built);
        auto service = container_->shared<Service>();
        if (!service) throw std::runtime_error("Module service missing");
        cnetboot::framework::web::service_api<Service> routes{{routes_, schema_,
            container_->shared<cnetboot::framework::saas::tenant_capsule_store>()}, std::move(service)};
        Module::bind(routes);
    }

    [[nodiscard]] auto client(std::vector<cnetmod::http::middleware_fn> middleware = {})
        -> cnetboot::framework::web::test_client
    {
        return cnetboot::framework::web::test_client{routes_, std::move(middleware)};
    }

    [[nodiscard]] auto proto() const -> std::string
    {
        return cnetboot::framework::web::wire::export_proto(routes_);
    }

    [[nodiscard]] auto schema() const noexcept -> const cnetboot::framework::web::openapi_builder&
    {
        return *schema_;
    }
};

} // namespace cnetboot::bootstrap
