module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Single-source-of-truth typed API router unifying runtime HTTP routing,
 *        RBAC required_permissions, OpenAPI 3.1 metadata, tenant_scope extraction,
 *        JSON body decoding, and std::expected response serialization.
 */
export module cnetboot.framework.web.api_router;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;

export namespace cnetboot::framework::web {


using api_result = std::expected<cnetmod::json::document,
    cnetboot::framework::error::error_code>;


struct api_route_spec
{
    std::string path;         ///< Express/cnetmod style, e.g. "/api/v1/billing/invoices/:id"
    std::string summary;
    std::string operation_id;
    std::string tag;
    std::string permission;   ///< Non-empty attaches RBAC required_permissions + OpenAPI x-permission.
    bool is_anonymous{false}; ///< True attaches allow_anonymous + OpenAPI requires_auth=false.
    int success_status{200};
    /// Optional explicit endpoint_metadata override (e.g. rate-limited or optional-auth routes).
    std::optional<cnetmod::http::endpoint_metadata> metadata{};
};


class api_router
{
public:
    api_router(cnetmod::http::router& routes,
        std::shared_ptr<openapi_builder> openapi = {},
        std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules = {}) noexcept
        : routes_{&routes},
          openapi_{std::move(openapi)},
          capsules_{std::move(capsules)}
    {
    }

    /// Adapts a coroutine returning task<api_result> into a standard HTTP handler.
    template <typename Handler>
    [[nodiscard]] static auto adapt_json(Handler&& handler)
    {
        return [fn = std::forward<Handler>(handler)](
                   cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            respond_expected(req, co_await fn(req));
        };
    }

    /// Writes an api_result directly to the HTTP response.
    static void respond_expected(cnetmod::http::request_context& req, api_result result)
    {
        if (!result)
            respond_error(req, result.error());
        else
            respond_document(req, std::move(*result));
    }

    /// Registers a typed tenant-scoped POST endpoint with automatic JSON body decoding.
    template <typename BodyDto, typename Handler>
    auto post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("POST", spec);
        const auto meta = build_metadata(spec);
        auto capsules = capsules_;
        routes_->post(
            spec.path,
            [capsules = std::move(capsules),
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto body = cnetmod::json::parse_lenient<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                respond_expected(req, co_await fn(*scope, *body));
            },
            meta);
        return *this;
    }

    /// Registers a tenant-scoped GET endpoint returning task<api_result>.
    template <typename Handler>
    auto get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("GET", spec);
        const auto meta = build_metadata(spec);
        auto capsules = capsules_;
        routes_->get(
            spec.path,
            [capsules = std::move(capsules),
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                respond_expected(req, co_await fn(*scope, req));
            },
            meta);
        return *this;
    }

    /// Registers a tenant-scoped DELETE endpoint returning task<api_result>.
    template <typename Handler>
    auto del(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("DELETE", spec);
        const auto meta = build_metadata(spec);
        auto capsules = capsules_;
        routes_->del(
            spec.path,
            [capsules = std::move(capsules),
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                respond_expected(req, co_await fn(*scope, req));
            },
            meta);
        return *this;
    }

    /// Registers a request-scoped GET endpoint returning task<api_result>.
    template <typename Handler>
    auto get_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("GET", spec);
        routes_->get(spec.path, adapt_json(std::forward<Handler>(handler)),
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped POST endpoint with automatic JSON body decoding.
    template <typename BodyDto, typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("POST", spec);
        routes_->post(
            spec.path,
            [fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto body = cnetmod::json::parse_lenient<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                respond_expected(req, co_await fn(req, *body));
            },
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped POST endpoint without body decoding returning task<api_result>.
    template <typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("POST", spec);
        routes_->post(spec.path, adapt_json(std::forward<Handler>(handler)),
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped PATCH endpoint with automatic JSON body decoding.
    template <typename BodyDto, typename Handler>
    auto patch_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("PATCH", spec);
        routes_->patch(
            spec.path,
            [fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto body = cnetmod::json::parse_lenient<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                respond_expected(req, co_await fn(req, *body));
            },
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped DELETE endpoint returning task<api_result>.
    template <typename Handler>
    auto del_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("DELETE", spec);
        routes_->del(spec.path, adapt_json(std::forward<Handler>(handler)),
            build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw GET handlers (e.g. /openapi.json or custom middleware wrappers).
    template <typename Handler>
    auto raw_get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("GET", spec);
        routes_->get(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw POST handlers (e.g. signed payment webhooks or SSE streams).
    template <typename Handler>
    auto raw_post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi("POST", spec);
        routes_->post(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
    }

private:
    [[nodiscard]] static auto to_openapi_path(std::string_view path) -> std::string
    {
        std::string out;
        out.reserve(path.size() + 4);
        std::size_t i = 0;
        while (i < path.size())
        {
            if (path[i] == ':')
            {
                ++i;
                out.push_back('{');
                while (i < path.size() && path[i] != '/')
                    out.push_back(path[i++]);
                out.push_back('}');
            }
            else
            {
                out.push_back(path[i++]);
            }
        }
        return out;
    }

    [[nodiscard]] static auto build_metadata(const api_route_spec& spec)
        -> cnetmod::http::endpoint_metadata
    {
        if (spec.metadata)
            return *spec.metadata;
        if (spec.is_anonymous)
            return anonymous();
        if (!spec.permission.empty())
            return cnetmod::http::endpoint_metadata{
                cnetmod::http::required_permissions{.all_of = {spec.permission}}};
        return {};
    }

    void record_openapi(std::string_view method, const api_route_spec& spec) const
    {
        if (!openapi_)
            return;
        openapi_operation op{
            .method = std::string{method},
            .path = to_openapi_path(spec.path),
            .summary = spec.summary,
            .operation_id = spec.operation_id,
            .permission = spec.permission,
            .requires_auth = !spec.is_anonymous,
            .success_status = spec.success_status,
        };
        if (!spec.tag.empty())
            op.tags.push_back(spec.tag);
        openapi_->add_operation(std::move(op));
    }

    [[nodiscard]] static auto extract_scope(const cnetmod::http::request_context& req,
        const cnetboot::framework::saas::tenant_capsule_store* capsules)
        -> std::expected<cnetboot::framework::saas::tenant_scope,
            cnetboot::framework::error::error_code>
    {
        if (capsules == nullptr)
            return std::unexpected{cnetboot::framework::error::error_code::tenant_invalid};
        const auto tenant_id = cnetboot::framework::tenant::current_tenant(req);
        if (auto issued = cnetboot::framework::saas::tenant_scope_issuer::issue_from_store(
                *capsules, tenant_id))
            return std::move(*issued);
        return std::unexpected{cnetboot::framework::error::error_code::tenant_invalid};
    }

    cnetmod::http::router* routes_;
    std::shared_ptr<openapi_builder> openapi_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
};

} // namespace cnetboot::framework::web
