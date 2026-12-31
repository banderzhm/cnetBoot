
module cnetboot.framework.web.openapi;

import std;
import cnetmod.json;

namespace cnetboot::framework::web {
namespace {

[[nodiscard]] auto lower_method(std::string_view method) -> std::string
{
    std::string out(method.size(), '\0');
    std::ranges::transform(method, out.begin(), [](char ch) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    return out;
}

} // namespace

openapi_builder::openapi_builder(openapi_info info)
    : info_{std::move(info)}
{}

auto openapi_builder::add_operation(openapi_operation op) -> openapi_builder&
{
    if (!op.operation_id.empty() && std::ranges::any_of(operations_, [&](const auto& existing) {
            return existing.operation_id == op.operation_id;
        }))
        throw std::invalid_argument("Duplicate OpenAPI operation ID: " + op.operation_id);
    // OpenAPI requires a declaration for each templated path segment.
    for (auto start = op.path.find('{'); start != std::string::npos;)
    {
        const auto end = op.path.find('}', start + 1);
        if (end == std::string::npos)
            break;
        const auto name = op.path.substr(start + 1, end - start - 1);
        auto existing = std::ranges::find_if(op.parameters, [&](const auto& param) {
            return param.in == "path" && param.name == name;
        });
        if (existing == op.parameters.end())
            op.parameters.push_back({.name = name, .in = "path", .required = true, .description = {}});
        else
            existing->required = true;
        start = op.path.find('{', end + 1);
    }
    operations_.push_back(std::move(op));
    return *this;
}

auto openapi_builder::build_document() const -> cnetmod::json::document
{
    auto paths = cnetmod::json::object();

    for (const auto& op : operations_)
    {
        if (!paths.contains(op.path))
            paths[op.path] = cnetmod::json::object();

        auto tags = cnetmod::json::array();
        for (const auto& tag : op.tags)
            tags.get_array().emplace_back(tag);

        auto params = cnetmod::json::array();
        for (const auto& p : op.parameters)
        {
            params.get_array().push_back(
                cnetmod::json::object({
                    {"name", p.name},
                    {"in", p.in},
                    {"required", p.required},
                    {"description", p.description},
                    {"schema", cnetmod::json::object({{"type", p.schema_type}})},
                }));
        }

        auto responses = cnetmod::json::object({
            {"400", cnetmod::json::object({{"description", "Invalid request"}})},
            {"401", cnetmod::json::object({{"description", "Unauthorized"}})},
            {"403", cnetmod::json::object({{"description", "Forbidden"}})},
        });
        auto success_resp = cnetmod::json::object({{"description", "Success"}});
        if (op.response_schema)
        {
            success_resp["content"] = cnetmod::json::object({
                {"application/json",
                    cnetmod::json::object({
                        {"schema", *op.response_schema},
                    })},
            });
        }
        if (!op.rpc_path.empty())
            success_resp["content"]["application/x-protobuf"] = cnetmod::json::object();
        if (op.binary_response || op.event_stream)
        {
            auto content = cnetmod::json::object();
            if (op.binary_response)
                content["application/octet-stream"] = cnetmod::json::object();
            if (op.event_stream)
            {
                content["application/json"] = cnetmod::json::object();
                content["text/event-stream"] = cnetmod::json::object();
            }
            success_resp["content"] = std::move(content);
            if (op.binary_response)
                responses["206"] = success_resp;
        }
        responses[std::to_string(op.success_status)] = std::move(success_resp);

        auto op_obj = cnetmod::json::object({
            {"summary", op.summary},
            {"operationId", op.operation_id},
            {"tags", std::move(tags)},
            {"responses", std::move(responses)},
        });
        if (op.binary_request)
        {
            op_obj["requestBody"] = cnetmod::json::object({
                {"required", true},
                {"content",
                    cnetmod::json::object({
                        {"application/octet-stream", cnetmod::json::object()},
                    })},
            });
        }
        else if (op.request_schema)
        {
            op_obj["requestBody"] = cnetmod::json::object({
                {"required", !op.optional_body},
                {"content",
                    cnetmod::json::object({
                        {"application/json",
                            cnetmod::json::object({
                                {"schema", *op.request_schema},
                            })},
                    })},
            });
        }
        if (!op.rpc_path.empty())
        {
            if (op.request_schema)
                op_obj["requestBody"]["content"]["application/x-protobuf"] = cnetmod::json::object();
            op_obj["x-grpc-path"] = op.rpc_path;
        }
        if (!params.get_array().empty())
            op_obj["parameters"] = std::move(params);
        if (!op.permission.empty())
            op_obj["x-permission"] = op.permission;
        if (op.requires_auth)
        {
            auto security = cnetmod::json::array();
            security.get_array().push_back(cnetmod::json::object({{"bearerAuth", cnetmod::json::array()}}));
            security.get_array().push_back(cnetmod::json::object({{"apiKeyAuth", cnetmod::json::array()}}));
            op_obj["security"] = std::move(security);
        }

        paths[op.path][lower_method(op.method)] = std::move(op_obj);
    }

    auto info = cnetmod::json::object({
        {"title", info_.title},
        {"version", info_.version},
    });
    if (!info_.description.empty())
        info["description"] = info_.description;

    auto security_schemes = cnetmod::json::object({
        {"bearerAuth",
            cnetmod::json::object({
                {"type", "http"},
                {"scheme", "bearer"},
                {"bearerFormat", "JWT"},
            })},
        {"apiKeyAuth",
            cnetmod::json::object({
                {"type", "apiKey"},
                {"in", "header"},
                {"name", "X-API-Key"},
            })},
    });

    return cnetmod::json::object({
        {"openapi", "3.1.0"},
        {"info", std::move(info)},
        {"paths", std::move(paths)},
        {"components",
            cnetmod::json::object({
                {"securitySchemes", std::move(security_schemes)},
            })},
    });
}

} // namespace cnetboot::framework::web
