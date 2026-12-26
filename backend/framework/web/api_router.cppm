module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Single-source-of-truth typed API router unifying runtime HTTP routing,
 *        RBAC required_permissions, compile-time OpenAPI 3.1 schema reflection,
 *        tenant_scope extraction, JSON body decoding, and std::expected response
 *        serialization.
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
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.schema_reflect;
import cnetboot.framework.web.validation;

export namespace cnetboot::framework::web {

template <typename T>
using typed_api_result = std::expected<T, cnetboot::framework::error::error_code>;

using api_result = typed_api_result<cnetmod::json::document>;

namespace detail {

template <typename T>
struct task_expected_value
{
    using type = void;
};

template <typename V, typename E>
struct task_expected_value<cnetmod::task<std::expected<V, E>>>
{
    using type = V;
};

template <typename TaskT>
using task_expected_value_t =
    typename task_expected_value<std::remove_cvref_t<TaskT>>::type;

} // namespace detail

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
    /// When > 0, attaches automatic payload-fingerprint anti-repeat-submit protection (409 on duplicate).
    std::int64_t repeat_submit_seconds{0};
    /// When > 0, attaches explicit Idempotency-Key protection with completed-response replay.
    std::int64_t idempotency_ttl_seconds{0};
    bool require_idempotency_key{false};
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

    [[nodiscard]] auto raw_router() noexcept -> cnetmod::http::router& { return *routes_; }
    [[nodiscard]] auto openapi() const noexcept -> const std::shared_ptr<openapi_builder>& { return openapi_; }
    [[nodiscard]] auto capsules() const noexcept
        -> const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& { return capsules_; }

    /// Extracts a verified tenant_scope from the current request using the configured store.
    [[nodiscard]] static auto resolve_tenant_scope(
        const cnetmod::http::request_context& req,
        const cnetboot::framework::saas::tenant_capsule_store* capsules)
        -> std::expected<cnetboot::framework::saas::tenant_scope,
            cnetboot::framework::error::error_code>
    {
        return extract_scope(req, capsules);
    }

    /// Converts Express-style ":id" paths to OpenAPI "{id}" paths.
    [[nodiscard]] static auto format_openapi_path(std::string_view path) -> std::string
    {
        return to_openapi_path(path);
    }

    /// Builds endpoint_metadata from an api_route_spec.
    [[nodiscard]] static auto make_metadata(const api_route_spec& spec)
        -> cnetmod::http::endpoint_metadata
    {
        return build_metadata(spec);
    }

    /// Writes an RFC 9457 Problem Details JSON response for validation failures.
    static void respond_validation_problem(cnetmod::http::request_context& req,
        const validation_result& vr)
    {
        auto field_errors = cnetmod::json::array();
        for (const auto& e : vr.errors())
        {
            field_errors.get_array().push_back(cnetmod::json::object({
                {"field", e.field},
                {"rule", e.rule},
                {"message", e.message},
            }));
        }
        auto problem = cnetmod::json::object({
            {"type", "urn:cnetboot:error:request.invalid_argument"},
            {"title", "Validation Failed"},
            {"status", 400},
            {"code", "REQUEST.INVALID_ARGUMENT"},
            {"detail", "One or more request fields failed validation"},
            {"errors", std::move(field_errors)},
        });
        respond_document(req, std::move(problem), cnetmod::http::status::bad_request);
        req.resp().set_header("Content-Type", "application/problem+json; charset=utf-8");
    }

    /// Runs compile-time `dto.validate(validator&)` or ADL `validate(dto, validator&)` if defined.
    template <typename BodyDto>
    [[nodiscard]] static auto run_dto_validation(cnetmod::http::request_context& req,
        const BodyDto& body) -> bool
    {
        if constexpr (requires(const BodyDto& b, validator& v) { b.validate(v); })
        {
            validator v;
            body.validate(v);
            if (auto checked = v.finish(); !checked)
            {
                respond_validation_problem(req, checked.error());
                return false;
            }
        }
        else if constexpr (requires(const BodyDto& b, validator& v) { validate(b, v); })
        {
            validator v;
            validate(body, v);
            if (auto checked = v.finish(); !checked)
            {
                respond_validation_problem(req, checked.error());
                return false;
            }
        }
        return true;
    }

    /// Writes any std::expected<T, error_code> to the HTTP response:
    /// - json::document -> respond_document
    /// - void           -> {"success": true}
    /// - typed DTO      -> respond_json<T> (direct JSON serialization)
    template <typename T>
    static void respond_expected(cnetmod::http::request_context& req,
        typed_api_result<T> result, int status = cnetmod::http::status::ok)
    {
        if (!result)
        {
            respond_error(req, result.error());
            return;
        }
        if constexpr (std::same_as<std::remove_cvref_t<T>, void>)
        {
            respond_document(req, cnetmod::json::object({{"success", true}}), status);
        }
        else if constexpr (std::same_as<std::remove_cvref_t<T>, cnetmod::json::document>)
        {
            respond_document(req, std::move(*result), status);
        }
        else
        {
            if (const auto encoded = cnetmod::json::write(*result))
                req.json(status, *encoded);
            else if constexpr (std::is_aggregate_v<std::remove_cvref_t<T>> &&
                !std::is_array_v<std::remove_cvref_t<T>>)
                respond_document(req, encode_response_body(*result), status);
            else
                respond_serialization_failure(req, encoded.error().message());
        }
    }

    /// Adapts a coroutine returning task<expected<T, error_code>> into a standard HTTP handler.
    template <typename Handler>
    [[nodiscard]] static auto adapt_json(Handler&& handler,
        int status = cnetmod::http::status::ok)
    {
        return [fn = std::forward<Handler>(handler), status](
                   cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            respond_expected(req, co_await fn(req), status);
        };
    }

    /// Registers a typed tenant-scoped POST endpoint with automatic JSON body decoding
    /// and compile-time OpenAPI request/response schema reflection.
    template <typename BodyDto, typename Handler>
    auto post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&, const BodyDto&>>;
        record_openapi<BodyDto, RespT>("POST", spec);
        const auto meta = build_metadata(spec);
        const auto status = spec.success_status;
        auto capsules = capsules_;
        routes_->post(
            spec.path,
            [capsules = std::move(capsules), status,
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto body = decode_request_body<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                if (!run_dto_validation(req, *body))
                    co_return;
                respond_expected(req, co_await fn(*scope, *body), status);
            },
            meta);
        return *this;
    }

    /// Registers a tenant-scoped GET endpoint returning task<expected<RespT, error_code>>.
    template <typename Handler>
    auto get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>>;
        record_openapi<void, RespT>("GET", spec);
        const auto meta = build_metadata(spec);
        const auto status = spec.success_status;
        auto capsules = capsules_;
        routes_->get(
            spec.path,
            [capsules = std::move(capsules), status,
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                respond_expected(req, co_await fn(*scope, req), status);
            },
            meta);
        return *this;
    }

    /// Registers a tenant-scoped DELETE endpoint returning task<expected<RespT, error_code>>.
    template <typename Handler>
    auto del(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>>;
        record_openapi<void, RespT>("DELETE", spec);
        const auto meta = build_metadata(spec);
        const auto status = spec.success_status;
        auto capsules = capsules_;
        routes_->del(
            spec.path,
            [capsules = std::move(capsules), status,
             fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                respond_expected(req, co_await fn(*scope, req), status);
            },
            meta);
        return *this;
    }

    /// Registers a request-scoped GET endpoint returning task<expected<RespT, error_code>>.
    template <typename Handler>
    auto get_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<
            std::invoke_result_t<Handler&, cnetmod::http::request_context&>>;
        record_openapi<void, RespT>("GET", spec);
        routes_->get(spec.path,
            adapt_json(std::forward<Handler>(handler), spec.success_status),
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped POST endpoint with automatic JSON body decoding
    /// and compile-time OpenAPI request/response schema reflection.
    template <typename BodyDto, typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, cnetmod::http::request_context&, const BodyDto&>>;
        record_openapi<BodyDto, RespT>("POST", spec);
        const auto status = spec.success_status;
        routes_->post(
            spec.path,
            [status, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto body = decode_request_body<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                if (!run_dto_validation(req, *body))
                    co_return;
                respond_expected(req, co_await fn(req, *body), status);
            },
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped POST endpoint without body decoding.
    template <typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<
            std::invoke_result_t<Handler&, cnetmod::http::request_context&>>;
        record_openapi<void, RespT>("POST", spec);
        routes_->post(spec.path,
            adapt_json(std::forward<Handler>(handler), spec.success_status),
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped PATCH endpoint with automatic JSON body decoding
    /// and compile-time OpenAPI request/response schema reflection.
    template <typename BodyDto, typename Handler>
    auto patch_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, cnetmod::http::request_context&, const BodyDto&>>;
        record_openapi<BodyDto, RespT>("PATCH", spec);
        const auto status = spec.success_status;
        routes_->patch(
            spec.path,
            [status, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto body = decode_request_body<BodyDto>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                if (!run_dto_validation(req, *body))
                    co_return;
                respond_expected(req, co_await fn(req, *body), status);
            },
            build_metadata(spec));
        return *this;
    }

    /// Registers a request-scoped DELETE endpoint returning task<expected<RespT, error_code>>.
    template <typename Handler>
    auto del_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<
            std::invoke_result_t<Handler&, cnetmod::http::request_context&>>;
        record_openapi<void, RespT>("DELETE", spec);
        routes_->del(spec.path,
            adapt_json(std::forward<Handler>(handler), spec.success_status),
            build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw GET handlers (e.g. /openapi.json or custom middleware wrappers).
    template <typename Handler>
    auto raw_get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("GET", spec);
        routes_->get(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw HEAD handlers (e.g. object metadata & Accept-Ranges probes).
    /// Register after exact-method routes on the same path because cnetmod::http::router
    /// dispatches HEAD via its fallback any() slot.
    template <typename Handler>
    auto raw_head(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("HEAD", spec);
        routes_->any(
            spec.path,
            [fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                if (req.method() != "HEAD")
                {
                    respond_error(req,
                        cnetboot::framework::error::error_code::request_method_not_allowed);
                    co_return;
                }
                co_await fn(req);
            },
            build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw POST handlers (e.g. signed payment webhooks or SSE streams).
    template <typename Handler>
    auto raw_post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("POST", spec);
        routes_->post(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
    }

    /// Escape hatch for raw PUT handlers (e.g. binary file uploads).
    template <typename Handler>
    auto raw_put(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("PUT", spec);
        routes_->put(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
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
        cnetmod::http::endpoint_metadata meta;
        if (spec.metadata)
            meta = *spec.metadata;
        else if (spec.is_anonymous)
            meta = anonymous();
        else if (!spec.permission.empty())
            meta = cnetmod::http::endpoint_metadata{
                cnetmod::http::required_permissions{.all_of = {spec.permission}}};

        if (spec.repeat_submit_seconds > 0)
            meta = with_repeat_submit(std::move(meta), spec.repeat_submit_seconds);
        if (spec.idempotency_ttl_seconds > 0 || spec.require_idempotency_key)
        {
            const auto ttl = spec.idempotency_ttl_seconds > 0
                ? spec.idempotency_ttl_seconds
                : 86400;
            meta = with_idempotency(std::move(meta), ttl, spec.require_idempotency_key);
        }
        return meta;
    }

    template <typename ReqDto, typename RespDto>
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
        if constexpr (!std::same_as<ReqDto, void>)
            op.request_schema = json_schema_for<ReqDto>();
        if constexpr (!std::same_as<RespDto, void> &&
            !std::same_as<std::remove_cvref_t<RespDto>, cnetmod::json::document>)
            op.response_schema = json_schema_for<RespDto>();
        openapi_->add_operation(std::move(op));
    }

    cnetmod::http::router* routes_;
    std::shared_ptr<openapi_builder> openapi_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
};

} // namespace cnetboot::framework::web
