module cnetboot.framework.web.wire;

import std;
import cnetmod.json;
import cnetmod.coro.task;
import cnetmod.protocol.http;

namespace cnetboot::framework::web::wire {
namespace http = cnetmod::http;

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
            if (c == '_' || c == '-' || c == ' ')
            {
                upper = true;
                continue;
            }
            if (upper && c >= 'a' && c <= 'z')
                c -= 'a' - 'A';
            result += c;
            upper = false;
        }
        if (end == name.npos)
            break;
        name.remove_prefix(end + 1);
    }
    // Preserve the original public service types across the migration.
    if (result == "EmailRegistrationRequest")
        return "EmailRequest";
    if (result == "EmailRegistrationResponse")
        return "EmailReply";
    if (result == "TokenResponse")
        return "TokenReply";
    if (result == "LogoutResponse")
        return "LogoutReply";
    if (result == "EmptyRequest")
        return "Empty";
    return result;
}

auto rpc_name(std::string_view tag, std::string_view operation) -> std::string
{
    if (!tag.empty() && operation.starts_with(tag) && operation.size() > tag.size() &&
        std::isupper(static_cast<unsigned char>(operation[tag.size()])))
        operation.remove_prefix(tag.size());
    if (operation.empty())
        throw std::invalid_argument("missing RPC operation ID");
    return "/cnetboot.v1." + identifier(tag.empty() ? "Api" : tag) + "Service/" + identifier(operation);
}

namespace {
// The snapshot is the framework's own exported grammar, not arbitrary .proto input.
auto previous(std::string_view name, std::string_view snapshot) -> std::vector<field>
{
    auto marker = "message " + std::string(name) + " {\n";
    auto pos = snapshot.find(marker);
    if (pos == snapshot.npos)
        return {};
    snapshot.remove_prefix(pos + marker.size());
    std::istringstream in{std::string(snapshot.substr(0, snapshot.find('}')))};
    std::vector<field> out;
    for (std::string line; std::getline(in, line);)
    {
        if (line.empty())
            continue;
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

auto resolve(std::string_view name, std::vector<field> fields, std::string_view snapshot)
    -> std::vector<field>
{
    auto old = previous(name, snapshot);
    std::set<std::uint32_t> used;
    for (const auto& f : old)
        used.insert(f.number);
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
        else if (!f.number)
            pending.push_back(&f);
        else if (!used.insert(f.number).second)
            throw std::logic_error("protobuf tag collision: " + f.name);
    }
    std::ranges::sort(pending, {}, &field::name);
    std::uint32_t next = 1;
    for (auto* f : pending)
    {
        while (used.contains(next) || (next >= 19000 && next <= 19999))
            ++next;
        if (next > 536870911)
            throw std::length_error("protobuf tag space exhausted");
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
        if (!services[service]
                .emplace(
                    method,
                    std::format("  rpc {}({}) returns ({});\n", method, c->request_name, c->response_name))
                .second)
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

} // namespace cnetboot::framework::web::wire
