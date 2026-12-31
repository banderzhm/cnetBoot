/**
 * @brief Ultra-lightweight pure-HTTP kernel bootstrapper.
 *
 * Links ONLY cnetmod::runtime, cnetmod::http, cnetboot::framework_core, and
 * cnetboot::framework_web — ZERO MySQL, ZERO Redis, ZERO ORM, ZERO MQ, ZERO
 * SaaS platform, and ZERO built-in business modules.
 */
export module cnetboot.bootstrap.http_kernel;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.test_client;

export namespace cnetboot::bootstrap {

struct http_kernel_options
{
    std::string title{"cnetBoot Minimal HTTP API"};
    std::string version{"1.0.0"};
    std::string default_tenant_id{"default"};
    std::string default_plan{"free"};
};

/**
 * @brief Pure-HTTP application container assembling typed api_router, OpenAPI 3.1
 *        metadata, in-memory COW tenant_capsule_store, and graceful drain tracker.
 */
class http_kernel_app
{
public:
    explicit http_kernel_app(http_kernel_options options = {})
        : options_{std::move(options)},
          openapi_{std::make_shared<cnetboot::framework::web::openapi_builder>(
              cnetboot::framework::web::openapi_info{
                  .title = options_.title,
                  .version = options_.version,
              })},
          capsules_{std::make_shared<cnetboot::framework::saas::tenant_capsule_store>()},
          api_{router_, openapi_, capsules_}
    {
        if (!options_.default_tenant_id.empty())
        {
            capsules_->put(
                cnetboot::framework::saas::tenant_capsule{
                    .tenant_id = options_.default_tenant_id,
                    .plan = options_.default_plan,
                    .version = 1,
                });
        }
    }

    [[nodiscard]] auto raw_router() noexcept -> cnetmod::http::router&
    {
        return router_;
    }
    [[nodiscard]] auto api() noexcept -> cnetboot::framework::web::api_router&
    {
        return api_;
    }
    [[nodiscard]] auto openapi() const noexcept
        -> const std::shared_ptr<cnetboot::framework::web::openapi_builder>&
    {
        return openapi_;
    }
    [[nodiscard]] auto capsules() const noexcept
        -> const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>&
    {
        return capsules_;
    }
    [[nodiscard]] auto drain() noexcept -> cnetboot::framework::saas::drain_tracker&
    {
        return drain_;
    }

    [[nodiscard]] auto make_test_client(std::vector<cnetmod::http::middleware_fn> middleware = {})
        -> cnetboot::framework::web::test_client
    {
        return cnetboot::framework::web::test_client{router_, std::move(middleware)};
    }

private:
    http_kernel_options options_;
    cnetmod::http::router router_;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
    cnetboot::framework::web::api_router api_;
    cnetboot::framework::saas::drain_tracker drain_;
};

} // namespace cnetboot::bootstrap
