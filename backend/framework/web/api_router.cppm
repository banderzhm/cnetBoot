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
import cnetboot.framework.web.wire;

export namespace cnetboot::framework::web {

template <typename T>
using typed_api_result = std::expected<T, cnetboot::framework::error::error_code>;

using api_result = typed_api_result<cnetmod::json::document>;

// The original HTTP URL always wins on HTTP endpoints.
inline auto route_parameter(const cnetmod::http::request_context& req, std::string_view key)
    -> std::string_view
{
    const auto* ep = req.endpoint();
    const auto* binding = ep ? ep->metadata.find<wire::contract>() : nullptr;
    if (!binding || req.path() != binding->rpc_path) return req.param(key);
    if (const auto* args = req.scope().find<wire::arguments>())
        if (auto it = args->path.find(key); it != args->path.end()) return it->second;
    std::string name{key};
    for (auto& ch : name)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return req.get_header("x-cnetboot-path-" + name);
}

inline auto route_query(const cnetmod::http::request_context& req) -> std::string_view
{
    const auto* ep = req.endpoint();
    const auto* binding = ep ? ep->metadata.find<wire::contract>() : nullptr;
    if (const auto* args = req.scope().find<wire::arguments>(); args && !args->query.empty())
        return args->query;
    return binding && req.path() == binding->rpc_path
        ? req.get_header("x-cnetboot-query") : req.query_string();
}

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
    std::size_t max_body_bytes{4 * 1024 * 1024};
    bool is_anonymous{false}; ///< True attaches allow_anonymous + OpenAPI requires_auth=false.
    int success_status{200};
    /// Optional explicit endpoint_metadata override (e.g. rate-limited or optional-auth routes).
    std::optional<cnetmod::http::endpoint_metadata> metadata{};
    /// When > 0, attaches automatic payload-fingerprint anti-repeat-submit protection (409 on duplicate).
    std::int64_t repeat_submit_seconds{0};
    /// When > 0, attaches explicit Idempotency-Key protection with completed-response replay.
    std::int64_t idempotency_ttl_seconds{0};
    bool require_idempotency_key{false};
    std::vector<openapi_parameter> parameters{};
    bool binary_request{false};
    bool binary_response{false};
    bool event_stream{false};
    std::optional<cnetmod::json::document> optional_body_schema{};
    // A handler can require fields that are optional during decoding for diagnostics.
    std::vector<std::string> required_body_fields{};
    std::function<cnetmod::http::handler_fn(cnetmod::http::handler_fn)> decorate{};
    std::optional<cnetmod::json::document> request_schema{};
    std::optional<cnetmod::json::document> response_schema{};
    std::string rpc_operation{};
};

class api_router
{
    template<class RespT, class Reply>
    static auto render_cached(std::string_view data, bool binary) -> std::optional<std::string>
    {
        if constexpr (std::is_void_v<RespT>) return binary ? std::string{} : std::string{R"({"success":true})"};
        else if constexpr (std::same_as<RespT, cnetmod::json::document>)
        {
            if (binary) return wire::message<Reply>{}.serialize({std::string{data}});
            auto obj = wire::message<Reply>{}.parse(data);
            if (obj) return obj->json;
        }
        else if (binary)
        {
            auto obj = decode_request_body<RespT>(data);
            if (!obj) return std::nullopt;
            if constexpr (detail::is_vector_v<RespT>) return wire::message<Reply>{}.serialize({std::move(*obj)});
            else return wire::message<Reply>{}.serialize(*obj);
        }
        else if (auto obj = wire::message<Reply>{}.parse(data))
        {
            if constexpr (detail::is_vector_v<RespT>) return encode_typed_json(obj->items).value();
            else return encode_typed_json(*obj).value();
        }
        return std::nullopt;
    }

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
            if (const auto encoded = encode_typed_json(*result))
                req.json(status, *encoded);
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

    template<typename BodyDto, typename Handler>
    auto post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using R = std::invoke_result_t<Handler&, const cnetboot::framework::saas::tenant_scope&, const BodyDto&>;
        return post_json<BodyDto>(std::move(spec),
            [capsules = capsules_, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req, const BodyDto& dto) -> R {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};
                co_return co_await fn(*scope, dto);
            });
    }

    template<typename Handler>
    auto get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using R = std::invoke_result_t<Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>;
        return get_json(std::move(spec),
            [capsules = capsules_, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> R {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};
                co_return co_await fn(*scope, req);
            });
    }

    template<typename Handler>
    auto del(api_route_spec spec, Handler&& handler) -> api_router&
    {
        using R = std::invoke_result_t<Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>;
        return del_json(std::move(spec),
            [capsules = capsules_, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req) -> R {
                const auto scope = extract_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};
                co_return co_await fn(*scope, req);
            });
    }

    template<typename Handler>
    auto get_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<wire::empty_request>("GET", std::move(spec),
            [fn = std::forward<Handler>(handler)](cnetmod::http::request_context& req,
                const wire::empty_request&) {
                    if constexpr (std::invocable<Handler&>) return fn();
                    else return fn(req);
                });
    }

    template<typename Handler>
    auto del_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<wire::empty_request>("DELETE", std::move(spec),
            [fn = std::forward<Handler>(handler)](cnetmod::http::request_context& req,
                const wire::empty_request&) {
                    if constexpr (std::invocable<Handler&>) return fn();
                    else return fn(req);
                });
    }

    template<typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<wire::empty_request>("POST", std::move(spec),
            [fn = std::forward<Handler>(handler)](cnetmod::http::request_context& req,
                const wire::empty_request&) {
                    if constexpr (std::invocable<Handler&>) return fn();
                    else return fn(req);
                });
    }

    // Bind a service directly. The member signature supplies both DTOs.
    template<class Service, class Result, class Argument>
    auto post(api_route_spec spec, std::shared_ptr<Service> service,
        Result (Service::*method)(Argument)) -> api_router&
    {
        if (!service || !method) throw std::invalid_argument("Missing service method");
        using Body = std::remove_cvref_t<Argument>;
        return unary<Body>("POST", std::move(spec),
            [service = std::move(service), method](const Body& body) {
                return std::invoke(method, *service, body);
            });
    }

    template<typename BodyDto, typename Handler>
    auto post_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<BodyDto>("POST", std::move(spec), std::forward<Handler>(handler));
    }

    template<typename BodyDto, typename Handler>
    auto put_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<BodyDto>("PUT", std::move(spec), std::forward<Handler>(handler));
    }

    template<typename BodyDto, typename Handler>
    auto patch_json(api_route_spec spec, Handler&& handler) -> api_router&
    {
        return unary<BodyDto>("PATCH", std::move(spec), std::forward<Handler>(handler));
    }

private:
    template<typename BodyDto, typename Handler>
    auto unary(std::string_view verb, api_route_spec spec, Handler&& handler) -> api_router&
    {
        if constexpr (std::invocable<Handler&, const BodyDto&, const wire::call&>)
            return bind_unary<BodyDto>(verb, std::move(spec),
                [fn = std::forward<Handler>(handler)](cnetmod::http::request_context& req,
                    const BodyDto& dto) -> std::invoke_result_t<Handler&, const BodyDto&, const wire::call&> {
                    auto context = wire::current_call(req);
                    co_return co_await std::invoke(fn, dto, context);
                });
        else if constexpr (std::invocable<Handler&, const BodyDto&>)
            return bind_unary<BodyDto>(verb, std::move(spec),
                [fn = std::forward<Handler>(handler)](cnetmod::http::request_context&, const BodyDto& dto) {
                    return std::invoke(fn, dto);
                });
        else
            return bind_unary<BodyDto>(verb, std::move(spec), std::forward<Handler>(handler));
    }

public:
    // A policy may supply projected message codecs instead of reflecting an entire entity.
    template<typename BodyDto, class Input = wire::message<BodyDto>, class Output = void, typename Handler>
    auto bind_unary(std::string_view verb, api_route_spec spec, Handler&& handler) -> api_router&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, cnetmod::http::request_context&, const BodyDto&>>;
        using Payload = std::conditional_t<detail::is_vector_v<RespT>,
            wire::list_value<typename detail::unwrap_vector<RespT>::type>, RespT>;
        using Reply = std::conditional_t<std::is_void_v<RespT>, wire::empty_request,
            std::conditional_t<std::same_as<RespT, cnetmod::json::document>, wire::json_value, Payload>>;
        if (verb != "GET" && verb != "POST" && verb != "PUT" && verb != "PATCH" && verb != "DELETE")
            throw std::invalid_argument("Unsupported unary method: " + std::string(verb));
        Input input;
        std::conditional_t<std::is_void_v<Output>, wire::message<Reply>, Output> output;
        wire::contract binding{};
        binding.max_bytes = spec.max_body_bytes;
        auto meta = build_metadata(spec);
        std::string rpc_path;
        if (wire::enabled())
        {
            auto operation = spec.rpc_operation.empty() ? spec.operation_id : spec.rpc_operation;
            if (operation.empty())
            {
                operation = std::string(verb) + spec.path;
                for (auto& ch : operation)
                    if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
            }
            rpc_path = wire::rpc_name(spec.tag, operation);
            binding.http_path = spec.path;
            binding.rpc_path = rpc_path;
            binding.request_name = input.declare(binding.definitions);
            binding.response_name = output.declare(binding.definitions);
            binding.verb = verb;
            binding.success_status = spec.success_status;
            for (auto& param : spec.parameters)
                if (param.in == "query")
                    binding.arguments.push_back({0, param.name, param.schema_type == "integer"
                        ? "optional int64" : param.schema_type == "boolean" ? "optional bool"
                        : param.schema_type == "number" ? "optional double" : "optional string"});
            wire::bind_arguments(binding, input.fields());
            if (spec.idempotency_ttl_seconds || spec.require_idempotency_key || spec.repeat_submit_seconds)
            {
                binding.normalize = [](std::string_view data, bool binary) -> std::optional<std::string> {
                    if constexpr (std::same_as<BodyDto, wire::empty_request> || std::same_as<BodyDto, cnetmod::json::document>) return std::string(data);
                    else
                    {
                        auto dto = binary ? Input{}.parse(data) : decode_request_body<BodyDto>(data);
                        if (!dto) return std::nullopt;
                        return Input{}.serialize(*dto);
                    }
                };
                binding.render = &render_cached<RespT, Reply>;
            }
            wire::record(*routes_, binding);
            meta.add(binding);
        }
        const bool optional = spec.optional_body_schema.has_value();
        if constexpr (std::same_as<BodyDto, wire::empty_request>)
            record_openapi<void, RespT>(verb, spec, rpc_path);
        else
            record_openapi<BodyDto, RespT>(verb, spec, rpc_path);
        auto fn = std::make_shared<std::decay_t<Handler>>(std::forward<Handler>(handler));
        cnetmod::http::handler_fn dispatch = [binding = std::move(binding), fn, optional, status = spec.success_status,
                            input = std::move(input), output = std::move(output)](
                            cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto media = wire::enabled() ? wire::negotiate(req, binding) : std::optional{wire::negotiation{}};
            if (!media)
                co_return;
            const auto decode = [&](std::string_view payload) -> std::optional<BodyDto>
            {
                std::optional<BodyDto> dto;
                if (media->input == wire::format::json || media->input == wire::format::grpc_json)
                {
                    if constexpr (std::same_as<BodyDto, wire::empty_request>)
                        dto.emplace();
                    else if constexpr (std::same_as<BodyDto, cnetmod::json::document>)
                    {
                        if (auto doc = cnetmod::json::parse_document(payload); doc && doc->is_object())
                            dto = std::move(*doc);
                    }
                    else if (optional && payload.empty())
                        dto.emplace();
                    else
                        dto = decode_request_body<BodyDto>(payload);
                }
                else
                    dto = input.parse(payload);
                if (!dto)
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                else if (!run_dto_validation(req, *dto))
                    return std::nullopt;
                return dto;
            };
            // Keep the common JSON route out of the type-erased RPC adapter.
            if (media->input == wire::format::json && media->output == wire::format::json)
            {
                const auto payload = co_await req.read_full_body();
                if (payload.size() > binding.max_bytes)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                if (auto dto = decode(payload))
                    respond_expected(req, co_await (*fn)(req, *dto), status);
                co_return;
            }
            co_await wire::invoke(req, binding, *media, status,
                [&](std::string_view payload) -> cnetmod::task<std::optional<std::string>>
                {
                    auto dto = decode(payload);
                    if (!dto)
                        co_return std::nullopt;
                    auto result = co_await (*fn)(req, *dto);
                    if (!result)
                    {
                        respond_error(req, result.error());
                        co_return std::nullopt;
                    }
                    if constexpr (std::is_void_v<RespT>)
                        co_return media->output == wire::format::grpc_json ? R"({"success":true})" : "";
                    else
                    {
                        if (media->output == wire::format::protobuf || media->output == wire::format::grpc_proto)
                        {
                            if constexpr (!std::is_void_v<Output>)
                                co_return output.serialize(*result);
                            else if constexpr (std::same_as<RespT, cnetmod::json::document>)
                                co_return output.serialize({encode_typed_json(*result).value()});
                            else if constexpr (detail::is_vector_v<RespT>)
                                co_return output.serialize({std::move(*result)});
                            else
                                co_return output.serialize(*result);
                        }
                        auto json = encode_typed_json(*result);
                        if (!json)
                        {
                            respond_serialization_failure(req, json.error().message());
                            co_return std::nullopt;
                        }
                        co_return std::move(*json);
                    }
                });
        };
        if (wire::enabled() && (spec.idempotency_ttl_seconds || spec.require_idempotency_key || spec.repeat_submit_seconds))
            dispatch = [fn = std::move(dispatch)](cnetmod::http::request_context& req) -> cnetmod::task<void> {
                if (auto* d = req.scope().find<deferred_idempotency>())
                    co_await d->execute(req, [&] { return fn(req); });
                else co_await fn(req);
            };
        if (spec.decorate) dispatch = spec.decorate(std::move(dispatch));
        if (verb == "GET") routes_->get(spec.path, dispatch, meta);
        else if (verb == "PUT") routes_->put(spec.path, dispatch, meta);
        else if (verb == "PATCH") routes_->patch(spec.path, dispatch, meta);
        else if (verb == "DELETE") routes_->del(spec.path, dispatch, meta);
        else routes_->post(spec.path, dispatch, meta);
        if (!rpc_path.empty())
            wire::mount_stream(*routes_, rpc_path, meta, spec.max_body_bytes);
        if (!rpc_path.empty())
            routes_->post(rpc_path, [fn = std::move(dispatch)](cnetmod::http::request_context& req)
                -> cnetmod::task<void> {
                const auto* c = req.endpoint()->metadata.find<wire::contract>();
                if (co_await wire::prepare(req, *c)) co_await fn(req);
            }, std::move(meta));
        return *this;
    }

public:
    /// Escape hatch for raw GET handlers (e.g. /openapi.json or custom middleware wrappers).
    template <typename Handler>
    auto raw_get(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("GET", spec);
        routes_->get(spec.path, std::forward<Handler>(handler), build_metadata(spec));
        return *this;
    }

    template <typename Handler>
    auto raw_delete(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<void, void>("DELETE", spec);
        routes_->del(spec.path, std::forward<Handler>(handler), build_metadata(spec));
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
    template <typename BodyDto = void, typename Handler>
    auto raw_post(api_route_spec spec, Handler&& handler) -> api_router&
    {
        record_openapi<BodyDto, void>("POST", spec);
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
    void record_openapi(std::string_view method, const api_route_spec& spec,
        std::string_view rpc_path = {}) const
    {
        if (!openapi_)
            return;
        openapi_operation op{
            .method = std::string{method},
            .path = to_openapi_path(spec.path),
            .summary = spec.summary,
            .operation_id = spec.operation_id,
            .parameters = spec.parameters,
            .permission = spec.permission,
            .requires_auth = !spec.is_anonymous,
            .success_status = spec.success_status,
            .request_schema = spec.optional_body_schema,
            .binary_request = spec.binary_request,
            .binary_response = spec.binary_response,
            .event_stream = spec.event_stream,
            .optional_body = spec.optional_body_schema.has_value(),
        };
        op.rpc_path = rpc_path;
        if (!spec.tag.empty())
            op.tags.push_back(spec.tag);
        if constexpr (!std::same_as<ReqDto, void> && !std::same_as<ReqDto, cnetmod::json::document>)
        {
            op.request_schema = json_schema_for<ReqDto>();
            if (!spec.required_body_fields.empty())
            {
                auto required = cnetmod::json::array();
                for (const auto& field : spec.required_body_fields)
                    required.get_array().emplace_back(field);
                (*op.request_schema)["required"] = std::move(required);
            }
        }
        if constexpr (!std::same_as<RespDto, void> &&
            !std::same_as<std::remove_cvref_t<RespDto>, cnetmod::json::document>)
            op.response_schema = json_schema_for<RespDto>();
        if (spec.request_schema) op.request_schema = spec.request_schema;
        if (spec.response_schema) op.response_schema = spec.response_schema;
        openapi_->add_operation(std::move(op));
    }

    cnetmod::http::router* routes_;
    std::shared_ptr<openapi_builder> openapi_;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules_;
};

} // namespace cnetboot::framework::web
