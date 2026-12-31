module cnetboot.framework.web.ts_sdk_emitter;

import std;
import cnetmod.json;
import cnetboot.framework.web.openapi;

namespace cnetboot::framework::web {
namespace {

[[nodiscard]] auto str_of(const cnetmod::json::document& node) -> std::string
{
    return cnetmod::json::from_document<std::string>(node).value_or("");
}

[[nodiscard]] auto to_pascal_case(std::string_view raw) -> std::string
{
    std::string out;
    out.reserve(raw.size());
    bool upper_next = true;
    for (const char ch : raw)
    {
        if (!std::isalnum(static_cast<unsigned char>(ch)))
        {
            upper_next = true;
            continue;
        }
        if (upper_next)
        {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
            upper_next = false;
        }
        else
        {
            out.push_back(ch);
        }
    }
    return out.empty() ? "Operation" : out;
}

[[nodiscard]] auto to_camel_case(std::string_view raw) -> std::string
{
    auto p = to_pascal_case(raw);
    if (!p.empty())
        p[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(p[0])));
    return p;
}

[[nodiscard]] auto upper_method(std::string_view method) -> std::string
{
    std::string out(method.size(), '\0');
    std::ranges::transform(method, out.begin(), [](char ch) {
        return static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    });
    return out;
}

[[nodiscard]] auto extract_path_params(std::string_view path) -> std::vector<std::string>
{
    std::vector<std::string> params;
    std::size_t pos = 0;
    while (pos < path.size())
    {
        const auto open = path.find('{', pos);
        if (open == std::string_view::npos)
            break;
        const auto close = path.find('}', open + 1);
        if (close == std::string_view::npos)
            break;
        params.emplace_back(path.substr(open + 1, close - open - 1));
        pos = close + 1;
    }
    return params;
}

[[nodiscard]] auto to_ts_template_path(std::string_view path) -> std::string
{
    std::string out;
    out.reserve(path.size() + 16);
    std::size_t pos = 0;
    while (pos < path.size())
    {
        const auto open = path.find('{', pos);
        if (open == std::string_view::npos)
        {
            out.append(path.substr(pos));
            break;
        }
        out.append(path.substr(pos, open - pos));
        const auto close = path.find('}', open + 1);
        if (close == std::string_view::npos)
        {
            out.append(path.substr(open));
            break;
        }
        const auto name = path.substr(open + 1, close - open - 1);
        out.append(std::format("${{encodeURIComponent(String({}))}}", name));
        pos = close + 1;
    }
    return out;
}

[[nodiscard]] auto schema_to_ts_type(const cnetmod::json::document& schema, int indent = 0) -> std::string
{
    if (!schema.is_object())
        return "unknown";
    const auto type = schema.contains("type") ? str_of(schema["type"]) : std::string{};
    if (type == "string")
        return "string";
    if (type == "integer" || type == "number")
        return "number";
    if (type == "boolean")
        return "boolean";
    if (type == "array")
    {
        if (schema.contains("items"))
            return std::format("Array<{}>", schema_to_ts_type(schema["items"], indent));
        return "unknown[]";
    }
    if (type == "object")
    {
        if (!schema.contains("properties") || !schema["properties"].is_object())
            return "Record<string, unknown>";

        std::set<std::string, std::less<>> required_set;
        if (schema.contains("required") && schema["required"].is_array())
        {
            for (const auto& req_item : schema["required"].get_array())
                required_set.insert(str_of(req_item));
        }

        const std::string pad(static_cast<std::size_t>(indent + 2), ' ');
        const std::string close_pad(static_cast<std::size_t>(indent), ' ');
        std::string body = "{\n";
        for (const auto& [field_name, field_schema] : schema["properties"].get_object())
        {
            const bool is_req = required_set.contains(field_name);
            body.append(
                std::format(
                    "{}{}{}: {};\n",
                    pad,
                    field_name,
                    is_req ? "" : "?",
                    schema_to_ts_type(field_schema, indent + 2)));
        }
        body.append(close_pad);
        body.push_back('}');
        return body;
    }
    return "unknown";
}

[[nodiscard]] auto param_ts_type(std::string_view schema_type) -> std::string_view
{
    if (schema_type == "integer" || schema_type == "number")
        return "number";
    if (schema_type == "boolean")
        return "boolean";
    return "string";
}

} // namespace

auto emit_typescript_sdk(const openapi_builder& openapi) -> std::string
{
    std::string out;
    out.reserve(8192);

    out.append(
        std::format(
            "// Auto-generated by cnetBoot self-describing OpenAPI engine\n"
            "// Title: {} (v{})\n"
            "// Do not edit manually; regenerate from GET /openapi/client.ts\n\n",
            openapi.info().title,
            openapi.info().version));

    out.append(
        "export interface CnetBootClientOptions {\n"
        "  baseUrl: string;\n"
        "  token?: string;\n"
        "  apiKey?: string;\n"
        "  tenantId?: string;\n"
        "  fetchImpl?: typeof fetch;\n"
        "}\n\n");

    // 1. Emit strongly-typed request/response interfaces
    std::set<std::string, std::less<>> emitted_interfaces;
    for (const auto& op : openapi.operations())
    {
        if (op.external_callback)
            continue;
        const auto base_name = to_pascal_case(
            op.operation_id.empty() ? std::format("{}_{}", op.method, op.path) : op.operation_id);

        if (op.request_schema)
        {
            const auto iface = std::format("{}Request", base_name);
            if (emitted_interfaces.insert(iface).second)
            {
                out.append(
                    std::format("export type {} = {};\n\n", iface, schema_to_ts_type(*op.request_schema)));
            }
        }
        if (op.response_schema)
        {
            const auto iface = std::format("{}Response", base_name);
            if (emitted_interfaces.insert(iface).second)
            {
                out.append(
                    std::format("export type {} = {};\n\n", iface, schema_to_ts_type(*op.response_schema)));
            }
        }
    }

    // 2. Emit client class
    out.append(
        "export class CnetBootClient {\n"
        "  private readonly baseUrl: string;\n"
        "  private readonly token?: string;\n"
        "  private readonly apiKey?: string;\n"
        "  private readonly tenantId?: string;\n"
        "  private readonly fetchImpl: typeof fetch;\n\n"
        "  constructor(options: CnetBootClientOptions) {\n"
        "    this.baseUrl = options.baseUrl.replace(/\\/+$/, '');\n"
        "    this.token = options.token;\n"
        "    this.apiKey = options.apiKey;\n"
        "    this.tenantId = options.tenantId;\n"
        "    this.fetchImpl = options.fetchImpl ?? globalThis.fetch.bind(globalThis);\n"
        "  }\n\n"
        "  private headers(hasBody: boolean): Record<string, string> {\n"
        "    const h: Record<string, string> = {};\n"
        "    if (hasBody) h['Content-Type'] = 'application/json';\n"
        "    if (this.token) h['Authorization'] = `Bearer ${this.token}`;\n"
        "    if (this.apiKey) h['X-API-Key'] = this.apiKey;\n"
        "    if (this.tenantId) h['X-Tenant-Id'] = this.tenantId;\n"
        "    return h;\n"
        "  }\n\n"
        "  private async request<T>(method: string, path: string, body?: unknown, binary = false, raw = "
        "false, range?: string): Promise<T> {\n"
        "    const headers = this.headers(!binary && body !== undefined);\n"
        "    if (range) headers['Range'] = range;\n"
        "    const res = await this.fetchImpl(`${this.baseUrl}${path}`, {\n"
        "      method,\n"
        "      headers,\n"
        "      body: binary ? body as BodyInit : body !== undefined ? JSON.stringify(body) : undefined,\n"
        "    });\n"
        "    if (!res.ok) {\n"
        "      throw new Error(`HTTP ${res.status} ${method} ${path}: ${await res.text()}`);\n"
        "    }\n"
        "    if (raw) return res as T;\n"
        "    if (res.status === 204) return undefined as T;\n"
        "    return (await res.json()) as T;\n"
        "  }\n");

    std::set<std::string, std::less<>> used_methods;
    for (const auto& op : openapi.operations())
    {
        if (op.external_callback)
            continue;
        const auto raw_id = op.operation_id.empty() ? std::format("{}_{}", op.method, op.path)
                                                    : op.operation_id;
        auto method_name = to_camel_case(raw_id);
        if (!used_methods.insert(method_name).second)
            throw std::logic_error("ambiguous SDK method " + method_name);

        const auto pascal_name = to_pascal_case(raw_id);
        const auto http_method = upper_method(op.method);
        const auto path_params = extract_path_params(op.path);

        std::vector<std::string> args;
        for (const auto& p : path_params)
            args.push_back(std::format("{}: string | number", p));

        if (op.binary_request)
            args.emplace_back("body: BodyInit");
        else if (op.request_schema)
            args.push_back(std::format("body{}: {}Request", op.optional_body ? "?" : "", pascal_name));

        std::vector<openapi_parameter> query_params;
        for (const auto& qp : op.parameters)
        {
            if (qp.in == "query")
                query_params.push_back(qp);
        }
        if (!query_params.empty())
        {
            bool required = false;
            std::string qtype = "{ ";
            for (const auto& qp : query_params)
            {
                required |= qp.required;
                qtype.append(
                    std::format(
                        "{}{}: {}; ",
                        qp.name,
                        qp.required ? "" : "?",
                        param_ts_type(qp.schema_type)));
            }
            qtype.push_back('}');
            args.push_back(std::format("query{}: {}", required ? "" : "?", qtype));
        }
        if (op.binary_response)
            args.emplace_back("range?: string");

        std::string arg_list;
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (i > 0)
                arg_list.append(", ");
            arg_list.append(args[i]);
        }

        const bool raw = op.binary_response || op.event_stream || http_method == "HEAD";
        const auto result = raw  ? std::string{"Response"}
            : op.response_schema ? std::format("{}Response", pascal_name)
                                 : std::string{"unknown"};
        const auto return_type = std::format("Promise<{}>", result);
        const auto ts_path = to_ts_template_path(op.path);

        out.append(std::format("\n  /** {} */\n", op.summary.empty() ? op.path : op.summary));
        out.append(std::format("  async {}({}): {} {{\n", method_name, arg_list, return_type));
        if (!query_params.empty())
        {
            out.append(
                "    const qs = new URLSearchParams();\n"
                "    if (query) {\n"
                "      for (const [k, v] of Object.entries(query)) {\n"
                "        if (v !== undefined && v !== null) qs.set(k, String(v));\n"
                "      }\n"
                "    }\n"
                "    const suffix = qs.toString() ? `?${qs.toString()}` : '';\n");
        }
        out.append(
            std::format(
                "    return this.request<{}>('{}', `{}{}`, {}, {}, {}{});\n",
                result,
                http_method,
                ts_path,
                query_params.empty() ? "" : "${suffix}",
                op.request_schema || op.binary_request ? "body" : "undefined",
                op.binary_request,
                raw,
                op.binary_response ? ", range" : ""));
        out.append("  }\n");
    }

    out.append("}\n");
    return out;
}

auto render_docs_html(std::string_view title, std::string_view spec_url) -> std::string
{
    return std::format(
        "<!doctype html>\n"
        "<html lang=\"en\">\n"
        "<head>\n"
        "  <meta charset=\"utf-8\" />\n"
        "  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1\" />\n"
        "  <title>{}</title>\n"
        "</head>\n"
        "<body>\n"
        "  <script id=\"api-reference\" data-url=\"{}\"></script>\n"
        "  <script src=\"https://cdn.jsdelivr.net/npm/@scalar/api-reference\"></script>\n"
        "</body>\n"
        "</html>\n",
        title,
        spec_url);
}

} // namespace cnetboot::framework::web
