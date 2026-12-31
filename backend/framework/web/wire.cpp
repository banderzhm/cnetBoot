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

auto history() -> std::string_view
{
    return
#include "wire_history.inc"
    ;
}

auto identifier(std::string_view name) -> std::string
{
    std::string result;
    while (!name.empty())
    {
        auto end = name.find_first_of("<>,");
        auto part = name.substr(0, end);
        part.remove_prefix(part.find_last_of(": ") + 1);
        bool upper = true;
        for (auto c : part)
        {
            if (c == '_' || c == '-' || c == ' ') { upper = true; continue; }
            if (upper && c >= 'a' && c <= 'z') c -= 'a' - 'A';
            result += c;
            upper = false;
        }
        if (end == name.npos) break;
        name.remove_prefix(end + 1);
    }
    // Preserve the original public service types across the migration.
    if (result == "EmailRegistrationRequest") return "EmailRequest";
    if (result == "EmailRegistrationResponse") return "EmailReply";
    if (result == "TokenResponse") return "TokenReply";
    if (result == "LogoutResponse") return "LogoutReply";
    if (result == "EmptyRequest") return "Empty";
    return result;
}

auto rpc_name(std::string_view tag, std::string_view operation) -> std::string
{
    if (!tag.empty() && operation.starts_with(tag) && operation.size() > tag.size() &&
        std::isupper(static_cast<unsigned char>(operation[tag.size()])))
        operation.remove_prefix(tag.size());
    if (operation.empty()) throw std::invalid_argument("missing RPC operation ID");
    return "/cnetboot.v1." + identifier(tag.empty() ? "Api" : tag) + "Service/" + identifier(operation);
}

namespace {
// The snapshot is the framework's own exported grammar, not arbitrary .proto input.
auto previous(std::string_view name, std::string_view snapshot) -> std::vector<field>
{
    auto marker = "message " + std::string(name) + " {\n";
    auto pos = snapshot.find(marker);
    if (pos == snapshot.npos) return {};
    snapshot.remove_prefix(pos + marker.size());
    std::istringstream in{std::string(snapshot.substr(0, snapshot.find('}')))};
    std::vector<field> out;
    for (std::string line; std::getline(in, line);)
    {
        if (line.empty()) continue;
        std::istringstream words(line);
        field f{};
        std::string eq;
        words >> f.type;
        if (f.type == "reserved")
        {
            words >> std::ws;
            if (words.peek() == '"')
            {
                std::string retired;
                if (!(words >> std::quoted(retired)) || !std::ranges::any_of(out, [&](const auto& prior) {
                        return prior.type == "reserved" && prior.name == retired;
                    }))
                    throw std::logic_error("unpaired reserved name");
                continue;
            }
            char delimiter{};
            if (!(words >> f.number >> delimiter >> eq >> f.name) || delimiter != ';' || eq != "//")
                throw std::logic_error("invalid reserved tag");
        }
        else
        {
            if (f.type == "optional" || f.type == "repeated")
            {
                words >> eq;
                f.type += " " + eq;
            }
            if (!(words >> f.name >> eq >> f.number) || eq != "=")
                throw std::logic_error("invalid published DTO field");
        }
        out.push_back(std::move(f));
    }
    return out;
}
}

auto resolve(std::string_view name, std::vector<field> fields,
    std::string_view snapshot) -> std::vector<field>
{
    auto old = previous(name, snapshot);
    std::set<std::uint32_t> used;
    for (const auto& f : old) used.insert(f.number);
    std::vector<field*> pending;
    for (auto& f : fields)
    {
        auto it = std::ranges::find(old, f.name, &field::name);
        if (it != old.end())
        {
            if (it->type != f.type || (f.number && it->number != f.number))
                throw std::logic_error(std::format("incompatible field {}.{}", name, f.name));
            f.number = it->number;
        }
        else if (!f.number) pending.push_back(&f);
        else if (!used.insert(f.number).second)
            throw std::logic_error("protobuf tag collision: " + f.name);
    }
    std::ranges::sort(pending, {}, &field::name);
    std::uint32_t next = 1;
    for (auto* f : pending)
    {
        while (used.contains(next) || (next >= 19000 && next <= 19999)) ++next;
        if (next > 536870911) throw std::length_error("protobuf tag space exhausted");
        f->number = next++;
    }
    return fields;
}

auto definition(std::string_view name, std::span<const field> fields) -> std::string
{
    std::string result = "message " + std::string(name) + " {\n";
    std::set<std::uint32_t> numbers;
    std::set<std::string> names;
    for (const auto& f : fields)
    {
        if (!f.number || f.number > 536870911 || (f.number >= 19000 && f.number <= 19999) ||
            !numbers.insert(f.number).second || !names.insert(f.name).second)
            throw std::invalid_argument("invalid or duplicate protobuf field");
        result += std::format("  {} {} = {};\n", f.type, f.name, f.number);
    }
    for (const auto& f : previous(name, history()))
        if (!names.contains(f.name))
            result += std::format("  reserved {}; // {}\n  reserved \"{}\";\n", f.number, f.name, f.name);
    return result + "}\n\n";
}

auto export_proto(const http::router& routes) -> std::string
{
    bindings all;
    for (const auto& route : routes.endpoints())
        if (const auto* c = route->metadata.find<contract>(); c && route->pattern == c->rpc_path)
            all.push_back(*c);
    return schema_for(all);
}

auto schema_for(const bindings& all) -> std::string
{
    std::map<std::string, std::string> messages;
    std::map<std::string, std::map<std::string, std::string>> services;
    for (const auto& entry : all)
    {
        const auto* c = &entry;
        auto declare = [&](const auto& name, const auto& body) {
            auto [it, added] = messages.emplace(name, body);
            if (!added && it->second != body)
                throw std::logic_error("conflicting protobuf message " + name);
        };
        for (const auto& [name, body] : c->definitions)
            declare(name, body);
        const auto pos = c->rpc_path.rfind('/');
        constexpr std::string_view prefix = "/cnetboot.v1.";
        const auto service = c->rpc_path.substr(prefix.size(), pos - prefix.size());
        const auto method = c->rpc_path.substr(pos + 1);
        if (!services[service].emplace(method, std::format("  rpc {}({}) returns ({});\n",
                method, c->request_name, c->response_name)).second)
            throw std::logic_error("duplicate rpc method " + c->rpc_path);
    }
    std::string result = "syntax = \"proto3\";\npackage cnetboot.v1;\n\n";
    for (const auto& [name, body] : messages)
        result += body;
    for (const auto& [service, methods] : services)
    {
        result += "service " + service + " {\n";
        for (const auto& [name, method] : methods)
            result += method;
        result += "}\n";
    }
    return result;
}

#ifdef CNETBOOT_WITH_GRPC
namespace grpc = cnetmod::grpc;
namespace proto = cnetmod::grpc::proto;
#endif

auto scan(std::span<const field> fields, std::string_view bytes, const receiver& accept) -> bool
{
#ifdef CNETBOOT_WITH_GRPC
    bool valid = true;
    auto consume = [&](const proto::field_view& item) -> bool {
        if (!item.number || item.number > 536870911) return false;
        auto it = std::ranges::lower_bound(fields, item.number, {}, &field::number);
        if (it == fields.end() || it->number != item.number) return true;
        auto type = std::string_view{it->type}.substr(it->type.find_last_of(' ') + 1);
        auto emit = [&](scalar value) {
            if (valid) valid = accept(*it, std::move(value));
        };
        // Proto3 clients pack repeated numeric fields by default.
        if (it->type.starts_with("repeated ") && item.type == proto::wire_type::length_delimited &&
            (type == "double" || type == "float" || type == "bool" || type == "int32" ||
             type == "int64" || type == "uint32" || type == "uint64"))
        {
            std::size_t pos = 0;
            while (pos < item.bytes.size())
            {
                if (type == "double" || type == "float")
                {
                    const std::size_t width = type == "double" ? 8 : 4;
                    if (item.bytes.size() - pos < width) return false;
                    std::uint64_t bits = 0;
                    for (std::size_t i = 0; i < width; ++i)
                        bits |= std::uint64_t(std::to_integer<unsigned>(item.bytes[pos++])) << (8 * i);
                    if (width == 8) emit(std::bit_cast<double>(bits));
                    else emit(std::bit_cast<float>(static_cast<std::uint32_t>(bits)));
                }
                else
                {
                    auto n = proto::decode_varint(item.bytes, pos);
                    if (!n) return false;
                    emit(*n);
                }
            }
        }
        else if (type == "double" && item.type == proto::wire_type::fixed64)
            emit(std::bit_cast<double>(item.fixed64_value));
        else if (type == "float" && item.type == proto::wire_type::fixed32)
            emit(std::bit_cast<float>(item.fixed32_value));
        else if (type == "bool" || type == "int32" || type == "uint32" ||
                 type == "int64" || type == "uint64")
        {
            if (item.type != proto::wire_type::varint) return false;
            emit(item.varint_value);
        }
        else
        {
            if (item.type != proto::wire_type::length_delimited || type == "double" || type == "float") return false;
            emit(std::string{reinterpret_cast<const char*>(item.bytes.data()), item.bytes.size()});
        }
        return valid;
    };
    auto parsed = proto::visit_message(std::as_bytes(std::span{bytes}), [&](const auto& item) {
        if (valid) valid = consume(item);
    });
    return parsed && valid;
#else
    return false;
#endif
}

// Dynamic route parameters have no compile-time member table.
auto decode(std::span<const field> fields, std::string_view bytes) -> std::optional<values>
{
    std::vector<field> order(fields.begin(), fields.end());
    std::ranges::sort(order, {}, &field::number);
    values result;
    if (!scan(order, bytes, [&](const field& f, scalar value) {
        result.emplace(f.number, std::move(value));
        return true;
    })) return std::nullopt;
    return result;
}

void append(std::vector<std::byte>& bytes, std::uint32_t id, const scalar& value)
{
#ifdef CNETBOOT_WITH_GRPC
    std::visit([&](const auto& v) {
        using V = std::remove_cvref_t<decltype(v)>;
        if constexpr (std::same_as<V, std::string>)
            proto::append_string(bytes, id, v);
        else if constexpr (std::same_as<V, std::uint64_t>)
            proto::append_uint64(bytes, id, v);
        else
        {
            using Bits = std::conditional_t<sizeof(V) == 4, std::uint32_t, std::uint64_t>;
            proto::append_key(bytes, id, sizeof(V) == 4 ? proto::wire_type::fixed32 : proto::wire_type::fixed64);
            auto bits = std::bit_cast<Bits>(v);
            for (unsigned i = 0; i < sizeof(V); ++i)
                bytes.push_back(static_cast<std::byte>((bits >> (8 * i)) & 255));
        }
    }, value);
#endif
}

auto encode(const values& fields) -> std::string
{
    std::vector<std::byte> bytes;
    for (const auto& [id, value] : fields) append(bytes, id, value);
    if (bytes.empty()) return {};
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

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
    case 400: case 422: return grpc::make_status(invalid_argument, "Invalid request");
    case 401: return grpc::make_status(unauthenticated, "Authentication required");
    case 403: return grpc::make_status(permission_denied, "Permission denied");
    case 404: return grpc::make_status(not_found, "Not found");
    case 409: return grpc::make_status(already_exists, "Conflict");
    case 413: case 429: return grpc::make_status(resource_exhausted, "Limit exceeded");
    case 503: return grpc::make_status(unavailable, "Service unavailable");
    case 408: case 504: return grpc::make_status(deadline_exceeded, "Deadline exceeded");
    default: return grpc::make_status(internal, "Operation failed");
    }
}
#endif
} // namespace
#ifdef CNETBOOT_WITH_GRPC
auto rpc_error(int code) -> grpc::status { return map_rpc_error(code); }
#endif

auto negotiate(http::request_context& req, const contract& binding) -> std::optional<negotiation>
{
    if (req.scope().find<stream_message>()) return negotiation{format::protobuf, format::protobuf};
    const auto type = content(req);
    if (type == "application/grpc" || type == "application/grpc+proto" ||
        type == "application/grpc+json")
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
        if (bytes.size() < 5 || bytes[0] != 0) return std::nullopt;
        std::uint32_t n = 0;
        for (int i = 1; i <= 4; ++i) n = (n << 8) | static_cast<unsigned char>(bytes[i]);
        bytes.remove_prefix(5);
        if (bytes.size() != n) return std::nullopt;
    }
    if (bytes.size() > limit) return std::nullopt;
    return bytes;
}

void bind_arguments(contract& c, std::vector<field> body)
{
    for (auto pos = c.http_path.find("/:"); pos != std::string::npos; )
    {
        auto end = c.http_path.find('/', pos + 2);
        auto key = c.http_path.substr(pos + 2, end - pos - 2);
        c.path_keys.insert(key);
        c.arguments.push_back({0, key, "optional string"});
        pos = c.http_path.find("/:", pos + 2);
    }
    if (c.arguments.empty()) return;
    auto n = body.size();
    body.insert(body.end(), c.arguments.begin(), c.arguments.end());
    c.request_name = c.rpc_path.substr(c.rpc_path.rfind('/') + 1) + "Request";
    body = resolve(c.request_name, std::move(body), history());
    c.arguments.assign(body.begin() + n, body.end());
    c.definitions[c.request_name] = definition(c.request_name, body);
}

auto prepare(http::request_context& req, const contract& c) -> cnetmod::task<bool>
{
    if (c.arguments.empty()) co_return true;
    auto bytes = co_await req.read_full_body();
    auto raw = payload(bytes, req.scope().find<stream_message>() ? format::protobuf : format::grpc_proto, c.max_bytes);
    if (!raw) co_return true; // The unary adapter reports framing errors.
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
                if (it == json->end()) continue;
                if (field.type == "optional int64")
                {
                    auto n = cnetmod::json::from_document<std::int64_t>(*it);
                    if (!n) { data.reset(); break; }
                    data->emplace(field.number, static_cast<std::uint64_t>(*n));
                }
                else if (field.type == "optional bool")
                {
                    auto value = cnetmod::json::from_document<bool>(*it);
                    if (!value) { data.reset(); break; }
                    data->emplace(field.number, static_cast<std::uint64_t>(*value));
                }
                else if (field.type == "optional double")
                {
                    auto value = cnetmod::json::from_document<double>(*it);
                    if (!value) { data.reset(); break; }
                    data->emplace(field.number, *value);
                }
                else if (it->is_string()) data->emplace(field.number, it->get<std::string>());
                else { data.reset(); break; }
            }
        }
    }
    else data = decode(c.arguments, *raw);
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
            : field.type == "optional bool" ? std::string(std::get<std::uint64_t>(it->second) ? "true" : "false")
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
            if (!args->query.empty()) args->query += '&';
            args->query += field.name + "=" + http::url_encode(value);
        }
    }
    req.scope().bind(std::move(args));
    co_return true;
}

auto adapt_errors() -> http::middleware_fn
{
    return [](http::request_context& req, http::next_fn next) -> cnetmod::task<void>
    {
        const auto* endpoint = req.endpoint();
        const auto* binding = endpoint ? endpoint->metadata.find<contract>() : nullptr;
        auto finish = binding && !req.scope().find<stream_message>() && !req.path().starts_with("/cnetboot.duplex.v1.") && content(req).starts_with("application/grpc")
            ? observe(binding->rpc_path) : std::function<void(bool)>{};
        try { co_await next(); }
        catch (...) { if (finish) finish(true); throw; }
#ifdef CNETBOOT_WITH_GRPC
        if (!endpoint || !endpoint->metadata.find<contract>())
            co_return;
        auto& response = req.resp();
        if (req.scope().find<stream_message>()) co_return;
        const auto type = content(req);
        if (response.status_code() >= 400 && response.version() == http::http_version::http_2 &&
            (type == "application/grpc" || type == "application/grpc+proto" || type == "application/grpc+json"))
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

auto invoke(http::request_context& req, const contract& binding,
    negotiation media, int success, operation handler) -> cnetmod::task<void>
{
#ifdef CNETBOOT_WITH_GRPC
    if (media.input == format::grpc_proto || media.input == format::grpc_json)
    {
        const auto encoding = req.get_header("grpc-encoding");
        if (!encoding.empty() && encoding != "identity")
        {
            req.resp() = grpc::make_status_response(grpc::make_status(
                grpc::status_code::unimplemented, "Only identity encoding is enabled"));
            req.resp().set_header("Content-Type", content(req));
            co_return;
        }
        auto fail = [&](grpc::status_code code, std::string reason) {
            req.resp() = grpc::make_status_response(grpc::make_status(code, std::move(reason)));
            req.resp().set_header("Content-Type", content(req));
        };
        using enum grpc::status_code;
        const auto views = req.borrowed_header_views();
        const auto size = views.empty() ? grpc::metadata_wire_size(grpc::metadata_from_headers(req.headers()))
                                        : grpc::metadata_wire_size(views);
        if (size > grpc::default_max_metadata_bytes)
            co_return fail(resource_exhausted, "Metadata too large");
        auto ctx = std::make_shared<call>(current_call(req));
        const auto timeout = views.empty() ? grpc::timeout_from_headers(req.headers()) : grpc::timeout_from_headers(views);
        if (timeout.count() > 0)
            ctx->deadline = std::chrono::steady_clock::now() + std::min(timeout, std::chrono::milliseconds{86400000});
        req.scope().bind(ctx);
        const auto body = co_await req.read_full_body();
        if (body.size() > binding.max_bytes + 5)
            co_return fail(resource_exhausted, "Request too large");
        const auto message = payload(body, media.input, binding.max_bytes);
        if (!message) co_return fail(invalid_argument, "Invalid unary frame");
        if (ctx->cancelled()) co_return fail(ctx->cancellation->is_cancelled() ? cancelled : deadline_exceeded, "Call expired");
        auto result = co_await handler(*message);
        if (ctx->cancelled()) co_return fail(ctx->cancellation->is_cancelled() ? cancelled : deadline_exceeded, "Call expired");
        if (!result) req.resp() = grpc::make_status_response(rpc_error(req.resp().status_code()));
        else if (result->size() > grpc::default_max_message_bytes)
            co_return fail(resource_exhausted, "Response too large");
        else
        {
            req.resp() = grpc::make_status_response({}, std::as_bytes(std::span{*result}));
            if (result->empty()) req.resp().set_body(std::string(5, char{}));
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
        req.resp().set_status(success).set_header("Content-Type", "application/x-protobuf")
            .set_body(std::move(*result));
}
} // namespace cnetboot::framework::web::wire
