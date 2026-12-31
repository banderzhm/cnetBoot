module cnetboot.framework.web.wire;

import std;
import cnetmod.json;
import cnetmod.coro.task;
import cnetmod.protocol.http;
#ifdef CNETBOOT_WITH_GRPC
import cnetmod.protocol.grpc;
#endif

namespace cnetboot::framework::web::wire {
namespace http = cnetmod::http;

auto enabled() noexcept -> bool
{
#ifdef CNETBOOT_WITH_GRPC
    return true;
#else
    return false;
#endif
}

#ifdef CNETBOOT_WITH_GRPC
namespace grpc = cnetmod::grpc;
#endif

namespace {
auto trim(std::string_view s) -> std::string_view
{
    s.remove_prefix(std::min(s.size(), s.find_first_not_of(" \t")));
    return s.substr(0, s.find_last_not_of(" \t") + 1);
}

auto lower(std::string_view s) -> std::string
{
    std::string result{s};
    for (char& ch : result)
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
    return result;
}

auto content(const http::request_context& req) -> std::string
{
    const auto value = req.get_header("Content-Type");
    return lower(trim(value.substr(0, value.find(';'))));
}

auto quality(std::string_view accept, std::string_view mime) -> double
{
    int specificity = -1;
    double best = 0;
    for (auto part : accept | std::views::split(','))
    {
        const auto range = trim(std::string_view{part});
        const auto type = trim(range.substr(0, range.find(';')));
        const int rank = type == mime ? 2 : type == "application/*" ? 1 : type == "*/*" ? 0 : -1;
        if (rank < 0 || rank < specificity)
            continue;
        double q = 1;
        for (auto parameter : range | std::views::split(';') | std::views::drop(1))
        {
            auto param = trim(std::string_view{parameter});
            if (!param.starts_with("q="))
                continue;
            param.remove_prefix(2);
            auto end = param.data() + param.size();
            const auto parsed = std::from_chars(param.data(), end, q);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !(q >= 0 && q <= 1))
                q = 0;
        }
        best = rank > specificity ? q : std::max(q, best);
        specificity = rank;
    }
    return best;
}

#ifdef CNETBOOT_WITH_GRPC
auto map_rpc_error(int code) -> grpc::status
{
    using enum grpc::status_code;
    switch (code)
    {
        case 400:
        case 422:
            return grpc::make_status(invalid_argument, "Invalid request");
        case 401:
            return grpc::make_status(unauthenticated, "Authentication required");
        case 403:
            return grpc::make_status(permission_denied, "Permission denied");
        case 404:
            return grpc::make_status(not_found, "Not found");
        case 409:
            return grpc::make_status(already_exists, "Conflict");
        case 413:
        case 429:
            return grpc::make_status(resource_exhausted, "Limit exceeded");
        case 503:
            return grpc::make_status(unavailable, "Service unavailable");
        case 408:
        case 504:
            return grpc::make_status(deadline_exceeded, "Deadline exceeded");
        default:
            return grpc::make_status(internal, "Operation failed");
    }
}
#endif
} // namespace
#ifdef CNETBOOT_WITH_GRPC
auto rpc_error(int code) -> grpc::status
{
    return map_rpc_error(code);
}
#endif

auto negotiate(http::request_context& req, const contract& binding) -> std::optional<negotiation>
{
    if (req.scope().find<stream_message>())
        return negotiation{format::protobuf, format::protobuf};
    const auto type = content(req);
    if (type == "application/grpc" || type == "application/grpc+proto" || type == "application/grpc+json")
    {
        if (req.resp().version() != http::http_version::http_2)
        {
            req.json(415, R"({"message":"gRPC requires HTTP/2"})");
            return std::nullopt;
        }
        auto f = type == "application/grpc+json" ? format::grpc_json : format::grpc_proto;
        return negotiation{f, f};
    }
    const bool proto_input = type == "application/x-protobuf";
    if (req.path() == binding.rpc_path || (!proto_input && !type.empty() && type != "application/json"))
    {
        req.json(415, R"({"message":"Unsupported content type"})");
        return std::nullopt;
    }
    const auto input = proto_input ? format::protobuf : format::json;
    const auto accept = lower(trim(req.get_header("Accept")));
    if (accept.empty() || accept == "*/*")
        return negotiation{input, input};
    const auto json = quality(accept, "application/json");
    const auto binary = quality(accept, "application/x-protobuf");
    if (std::max(json, binary) == 0)
    {
        req.json(406, R"({"message":"Unsupported response type"})");
        return std::nullopt;
    }
    return negotiation{input, binary == json ? input : binary > json ? format::protobuf : format::json};
}

auto payload(std::string_view bytes, format input, std::size_t limit) -> std::optional<std::string_view>
{
    if (input == format::grpc_proto || input == format::grpc_json)
    {
        if (bytes.size() < 5 || bytes[0] != 0)
            return std::nullopt;
        std::uint32_t n = 0;
        for (int i = 1; i <= 4; ++i)
            n = (n << 8) | static_cast<unsigned char>(bytes[i]);
        bytes.remove_prefix(5);
        if (bytes.size() != n)
            return std::nullopt;
    }
    if (bytes.size() > limit)
        return std::nullopt;
    return bytes;
}

void bind_arguments(contract& c, std::vector<field> body)
{
    for (auto pos = c.http_path.find("/:"); pos != std::string::npos;)
    {
        auto end = c.http_path.find('/', pos + 2);
        auto key = c.http_path.substr(pos + 2, end - pos - 2);
        c.path_keys.insert(key);
        c.arguments.push_back({0, key, "optional string"});
        pos = c.http_path.find("/:", pos + 2);
    }
    if (c.arguments.empty())
        return;
    auto n = body.size();
    body.insert(body.end(), c.arguments.begin(), c.arguments.end());
    c.request_name = c.rpc_path.substr(c.rpc_path.rfind('/') + 1) + "Request";
    body = resolve(c.request_name, std::move(body), history());
    c.arguments.assign(body.begin() + n, body.end());
    c.definitions[c.request_name] = definition(c.request_name, body);
}

auto prepare(http::request_context& req, const contract& c) -> cnetmod::task<bool>
{
    if (c.arguments.empty())
        co_return true;
    auto bytes = co_await req.read_full_body();
    auto raw = payload(
        bytes,
        req.scope().find<stream_message>() ? format::protobuf : format::grpc_proto,
        c.max_bytes);
    if (!raw)
        co_return true; // The unary adapter reports framing errors.
    std::optional<values> data;
    if (content(req) == "application/grpc+json")
    {
        auto json = cnetmod::json::parse_document(*raw);
        if (json && json->is_object())
        {
            data.emplace();
            for (const auto& field : c.arguments)
            {
                auto it = json->find(field.name);
                if (it == json->end())
                    continue;
                if (field.type == "optional int64")
                {
                    auto n = cnetmod::json::from_document<std::int64_t>(*it);
                    if (!n)
                    {
                        data.reset();
                        break;
                    }
                    data->emplace(field.number, static_cast<std::uint64_t>(*n));
                }
                else if (field.type == "optional bool")
                {
                    auto value = cnetmod::json::from_document<bool>(*it);
                    if (!value)
                    {
                        data.reset();
                        break;
                    }
                    data->emplace(field.number, static_cast<std::uint64_t>(*value));
                }
                else if (field.type == "optional double")
                {
                    auto value = cnetmod::json::from_document<double>(*it);
                    if (!value)
                    {
                        data.reset();
                        break;
                    }
                    data->emplace(field.number, *value);
                }
                else if (it->is_string())
                    data->emplace(field.number, it->get<std::string>());
                else
                {
                    data.reset();
                    break;
                }
            }
        }
    }
    else
        data = decode(c.arguments, *raw);
    if (!data)
    {
        req.json(400, "{}");
        co_return false;
    }
    auto args = std::make_shared<arguments>();
    for (const auto& field : c.arguments)
    {
        auto it = data->find(field.number);
        if (it == data->end())
        {
            if (c.path_keys.contains(field.name) &&
                req.get_header("x-cnetboot-path-" + lower(field.name)).empty())
            {
                req.json(400, "{}");
                co_return false;
            }
            continue;
        }
        auto value = field.type == "optional int64"
            ? std::to_string(static_cast<std::int64_t>(std::get<std::uint64_t>(it->second)))
            : field.type == "optional bool"
            ? std::string(std::get<std::uint64_t>(it->second) ? "true" : "false")
            : field.type == "optional double" ? std::format("{}", std::get<double>(it->second))
                                              : std::get<std::string>(it->second);
        if (data->count(field.number) != 1 || value.contains('\0'))
        {
            req.json(400, "{}");
            co_return false;
        }
        if (c.path_keys.contains(field.name))
        {
            auto legacy = req.get_header("x-cnetboot-path-" + lower(field.name));
            if (value.empty() || value.contains('/') || (!legacy.empty() && legacy != value))
            {
                req.json(400, "{}");
                co_return false;
            }
            args->path.emplace(field.name, std::move(value));
        }
        else
        {
            if (!req.get_header("x-cnetboot-query").empty())
            {
                req.json(400, "{}");
                co_return false;
            }
            if (!args->query.empty())
                args->query += '&';
            args->query += field.name + "=" + http::url_encode(value);
        }
    }
    req.scope().bind(std::move(args));
    co_return true;
}

auto adapt_errors() -> http::middleware_fn
{
    return [](http::request_context& req, http::next_fn next) -> cnetmod::task<void> {
        const auto* endpoint = req.endpoint();
        const auto* binding = endpoint ? endpoint->metadata.find<contract>() : nullptr;
        auto finish = binding && !req.scope().find<stream_message>() &&
                !req.path().starts_with("/cnetboot.duplex.v1.") &&
                content(req).starts_with("application/grpc")
            ? observe(binding->rpc_path)
            : std::function<void(bool)>{};
        try
        {
            co_await next();
        }
        catch (...)
        {
            if (finish)
                finish(true);
            throw;
        }
#ifdef CNETBOOT_WITH_GRPC
        if (!endpoint || !endpoint->metadata.find<contract>())
            co_return;
        auto& response = req.resp();
        if (req.scope().find<stream_message>())
            co_return;
        const auto type = content(req);
        if (response.status_code() >= 400 && response.version() == http::http_version::http_2 &&
            (type == "application/grpc" || type == "application/grpc+proto" ||
                type == "application/grpc+json"))
        {
            response = grpc::make_status_response(rpc_error(response.status_code()));
            response.set_header("Content-Type", type);
        }
        else if (!type.starts_with("application/grpc"))
            response.append_header("Vary", "Accept, Content-Type");
        if (finish)
        {
            const auto& trailers = response.trailers();
            auto it = trailers.find("grpc-status");
            finish(it == trailers.end() || it->second != "0");
        }
#endif
    };
}

auto invoke(
    http::request_context& req,
    const contract& binding,
    negotiation media,
    int success,
    operation handler) -> cnetmod::task<void>
{
#ifdef CNETBOOT_WITH_GRPC
    if (media.input == format::grpc_proto || media.input == format::grpc_json)
    {
        const auto encoding = req.get_header("grpc-encoding");
        if (!encoding.empty() && encoding != "identity")
        {
            req.resp() = grpc::make_status_response(
                grpc::make_status(grpc::status_code::unimplemented, "Only identity encoding is enabled"));
            req.resp().set_header("Content-Type", content(req));
            co_return;
        }
        auto fail = [&](grpc::status_code code, std::string reason) {
            req.resp() = grpc::make_status_response(grpc::make_status(code, std::move(reason)));
            req.resp().set_header("Content-Type", content(req));
        };
        using enum grpc::status_code;
        const auto views = req.borrowed_header_views();
        const auto size = views.empty()
            ? grpc::metadata_wire_size(grpc::metadata_from_headers(req.headers()))
            : grpc::metadata_wire_size(views);
        if (size > grpc::default_max_metadata_bytes)
            co_return fail(resource_exhausted, "Metadata too large");
        auto ctx = std::make_shared<call>(current_call(req));
        const auto timeout = views.empty() ? grpc::timeout_from_headers(req.headers())
                                           : grpc::timeout_from_headers(views);
        if (timeout.count() > 0)
            ctx->deadline = std::chrono::steady_clock::now() +
                std::min(timeout, std::chrono::milliseconds{86400000});
        req.scope().bind(ctx);
        const auto body = co_await req.read_full_body();
        if (body.size() > binding.max_bytes + 5)
            co_return fail(resource_exhausted, "Request too large");
        const auto message = payload(body, media.input, binding.max_bytes);
        if (!message)
            co_return fail(invalid_argument, "Invalid unary frame");
        if (ctx->cancelled())
            co_return fail(
                ctx->cancellation->is_cancelled() ? cancelled : deadline_exceeded,
                "Call expired");
        auto result = co_await handler(*message);
        if (ctx->cancelled())
            co_return fail(
                ctx->cancellation->is_cancelled() ? cancelled : deadline_exceeded,
                "Call expired");
        if (!result)
            req.resp() = grpc::make_status_response(rpc_error(req.resp().status_code()));
        else if (result->size() > grpc::default_max_message_bytes)
            co_return fail(resource_exhausted, "Response too large");
        else
        {
            req.resp() = grpc::make_status_response({}, std::as_bytes(std::span{*result}));
            if (result->empty())
                req.resp().set_body(std::string(5, char{}));
        }
        req.resp().set_header("Content-Type", content(req));
        co_return;
    }
#endif
    if (auto* parent = req.scope().find<call>(); parent && parent->cancelled())
    {
        req.resp().set_status(504);
        co_return;
    }
    auto bytes = co_await req.read_full_body();
    if (bytes.size() > binding.max_bytes)
    {
        req.json(413, R"({"message":"Request exceeds size limit"})");
        co_return;
    }
    auto result = co_await handler(bytes);
    if (!result)
        co_return;
    if (media.output == format::json)
        req.json(success, *result);
    else
        req.resp()
            .set_status(success)
            .set_header("Content-Type", "application/x-protobuf")
            .set_body(std::move(*result));
}
} // namespace cnetboot::framework::web::wire
