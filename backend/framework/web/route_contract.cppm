module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.framework.web.route_contract;

import std;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.schema_reflect;

export namespace cnetboot::framework::web {

struct api_route_spec
{
    std::string path; ///< Express/cnetmod style, e.g. "/api/v1/billing/invoices/:id"
    std::string summary;
    std::string operation_id;
    std::string tag;
    std::string permission; ///< Non-empty attaches RBAC required_permissions + OpenAPI x-permission.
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
    bool external_callback{};
};

namespace detail {

[[nodiscard]] inline auto to_openapi_path(std::string_view path) -> std::string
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

[[nodiscard]] inline auto build_metadata(const api_route_spec& spec) -> cnetmod::http::endpoint_metadata
{
    cnetmod::http::endpoint_metadata meta;
    if (spec.metadata)
        meta = *spec.metadata;
    else if (spec.is_anonymous)
        meta = anonymous();
    else if (!spec.permission.empty())
        meta = cnetmod::http::endpoint_metadata{
            cnetmod::http::required_permissions{.all_of = {spec.permission}}
        };

    if (spec.repeat_submit_seconds > 0)
        meta = with_repeat_submit(std::move(meta), spec.repeat_submit_seconds);
    if (spec.idempotency_ttl_seconds > 0 || spec.require_idempotency_key)
    {
        const auto ttl = spec.idempotency_ttl_seconds > 0 ? spec.idempotency_ttl_seconds : 86400;
        meta = with_idempotency(std::move(meta), ttl, spec.require_idempotency_key);
    }
    return meta;
}

template <typename ReqDto, typename RespDto>
void record_openapi(
    const std::shared_ptr<openapi_builder>& openapi,
    std::string_view method,
    const api_route_spec& spec,
    std::string_view rpc_path = {})
{
    if (!openapi)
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
    op.external_callback = spec.external_callback;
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
    if (spec.request_schema)
        op.request_schema = spec.request_schema;
    if (spec.response_schema)
        op.response_schema = spec.response_schema;
    openapi->add_operation(std::move(op));
}

} // namespace detail

} // namespace cnetboot::framework::web
