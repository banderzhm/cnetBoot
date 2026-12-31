module cnetboot.framework.web.wire;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.protocol.http;
import cnetmod.coro.task;
#ifdef CNETBOOT_WITH_GRPC
import cnetmod.protocol.grpc;
import cnetmod.io.io_context;
import cnetmod.core.socket;
#endif

namespace cnetboot::framework::web::wire {
namespace http = cnetmod::http;
#ifdef CNETBOOT_WITH_GRPC
namespace grpc = cnetmod::grpc;
auto rpc_error(int code) -> grpc::status;
namespace proto = grpc::proto;
namespace reflection = grpc::reflection;
namespace {
grpc::governance::call_statistics_registry stats;
using buffer = grpc::byte_buffer;
using proto::append_bytes;
using proto::append_string;
using proto::append_uint64;

// Assemble FileDescriptorProto from the mounted routes. Optional scalars
// need a synthetic oneof for proto3 presence in dynamic clients.
struct catalog
{
    buffer descriptor;
    buffer duplex;
    std::set<std::string> duplex_symbols;
    std::vector<std::string> services;
    std::set<std::string> symbols;
    explicit catalog(const bindings& routes)
    {
        // cnetmod skips oneof blocks. Flatten our generated choices for
        // parsing and restore the oneof indices in the descriptor below.
        std::string normalized;
        std::set<std::string> choices;
        std::string current;
        std::istringstream lines(schema_for(routes));
        for (std::string line; std::getline(lines, line);)
        {
            if (line.starts_with("message "))
                current = line.substr(8, line.size() - 10);
            if (line == "  oneof selection {")
            {
                choices.insert(current);
                continue;
            }
            if (line == "  }")
                continue;
            normalized += line + "\n";
        }
        auto file = proto::parse_schema(normalized);
        if (!file)
            throw std::logic_error("invalid runtime gRPC schema");
        auto qualify = [&](const auto& name) {
            return "." + file->package + "." + name;
        };
        append_string(descriptor, 1, "cnetboot.proto");
        append_string(descriptor, 2, file->package);
        append_string(descriptor, 12, "proto3");
        const std::map<std::string, unsigned> types{
            {"double", 1},
            {"float", 2},
            {"int64", 3},
            {"uint64", 4},
            {"int32", 5},
            {"bool", 8},
            {"string", 9},
            {"bytes", 12},
            {"uint32", 13}
        };
        for (const auto& message : file->messages)
        {
            buffer msg;
            append_string(msg, 1, message.name);
            symbols.insert(file->package + "." + message.name);
            int index = 0;
            if (choices.contains(message.name))
            {
                buffer group;
                append_string(group, 1, "selection");
                append_bytes(msg, 8, group);
            }
            for (const auto& f : message.fields)
            {
                buffer field;
                append_string(field, 1, f.name);
                append_uint64(field, 3, f.number);
                append_uint64(field, 4, f.label == "repeated" ? 3 : 1);
                if (auto it = types.find(f.type); it != types.end())
                    append_uint64(field, 5, it->second);
                else
                {
                    append_uint64(field, 5, 11);
                    append_string(field, 6, qualify(f.type));
                }
                if (choices.contains(message.name))
                    append_uint64(field, 9, 0);
                else if (f.label == "optional")
                {
                    buffer oneof;
                    append_string(oneof, 1, "_" + f.name);
                    append_bytes(msg, 8, oneof);
                    append_uint64(field, 9, index++);
                    append_uint64(field, 17, 1);
                }
                append_bytes(msg, 2, field);
            }
            append_bytes(descriptor, 4, msg);
        }
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
        append_string(duplex, 1, "duplex.proto");
        append_string(duplex, 2, "cnetboot.duplex.v1");
        append_string(duplex, 3, "cnetboot.proto");
        append_string(duplex, 12, "proto3");
#endif
        for (const auto& service : file->services)
        {
            buffer entry;
            auto name = file->package + "." + service.name;
            services.push_back(name);
            symbols.insert(name);
            append_string(entry, 1, service.name);
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
            buffer stream_entry;
            auto stream_service = "cnetboot.duplex.v1." + service.name + "Duplex";
            services.push_back(stream_service);
            duplex_symbols.insert(stream_service);
            append_string(stream_entry, 1, service.name + "Duplex");
#endif
            for (const auto& method : service.rpcs)
            {
                buffer rpc;
                symbols.insert(name + "." + method.name);
                append_string(rpc, 1, method.name);
                append_string(rpc, 2, qualify(method.request_type));
                append_string(rpc, 3, qualify(method.response_type));
                if (method.client_streaming)
                    append_uint64(rpc, 5, 1);
                if (method.server_streaming)
                    append_uint64(rpc, 6, 1);
                append_bytes(entry, 2, rpc);
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
                duplex_symbols.insert(stream_service + "." + method.name);
                append_uint64(rpc, 5, 1);
                append_uint64(rpc, 6, 1);
                append_bytes(stream_entry, 2, rpc);
#endif
            }
            append_bytes(descriptor, 6, entry);
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
            append_bytes(duplex, 6, stream_entry);
#endif
        }
    }
};

struct runtime
{
    grpc::service_router server;
    std::once_flag once;
    std::optional<catalog> schema;

    auto reflect_one(const buffer& request) -> std::expected<buffer, grpc::status>
    {
        auto parsed = reflection::decode_request(request);
        if (!parsed)
            return std::unexpected(parsed.error());
        using enum reflection::request_kind;
        buffer reply;
        const bool stream = !schema->duplex.empty() &&
            ((parsed->kind == file_by_filename && parsed->value == "duplex.proto") ||
                (parsed->kind == file_containing_symbol && schema->duplex_symbols.contains(parsed->value)));
        if (parsed->kind == list_services)
            reply = reflection::encode_list_services_response(request, schema->services);
        else if (stream || (parsed->kind == file_by_filename && parsed->value == "cnetboot.proto") ||
            (parsed->kind == file_containing_symbol && schema->symbols.contains(parsed->value)))
        {
            buffer file;
            if (stream)
                append_bytes(file, 1, schema->duplex);
            append_bytes(file, 1, schema->descriptor);
            append_bytes(reply, 2, request);
            append_bytes(reply, 4, file);
        }
        else
            reply = reflection::encode_error_response(
                request,
                grpc::status_code::not_found,
                "Unknown descriptor");
        return reply;
    }

    runtime(std::function<bool()> serving, bool reflect)
    {
        server.add_unary_sync(
            "grpc.health.v1.Health",
            "Check",
            [this, serving = std::move(serving)](
                std::span<const std::byte> raw) -> std::expected<buffer, grpc::status> {
                auto name = grpc::health::decode_request(raw);
                if (!name)
                    return std::unexpected(name.error());
                if (!name->empty() && !std::ranges::contains(schema->services, *name))
                    return std::unexpected(
                        grpc::make_status(grpc::status_code::not_found, "Unknown service"));
                return grpc::health::encode_response(
                    serving() ? grpc::health::serving_status::serving
                              : grpc::health::serving_status::not_serving);
            });
        if (!reflect)
            return;
        for (auto name : {reflection::v1_service, reflection::v1alpha_service})
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
            server.add_duplex(
                std::string(name),
                "ServerReflectionInfo",
                [this](grpc::stream_reader& read, const grpc::call_context&) -> grpc::response_stream {
                    std::size_t budget = grpc::default_max_message_bytes;
                    for (unsigned count = 0;; ++count)
                    {
                        auto request = co_await read();
                        if (!request)
                        {
                            co_yield std::unexpected(request.error());
                            co_return;
                        }
                        if (!*request)
                            co_return;
                        auto reply = reflect_one(**request);
                        if (!reply)
                        {
                            co_yield std::unexpected(reply.error());
                            co_return;
                        }
                        if (count >= 128 || reply->size() > budget)
                        {
                            co_yield std::unexpected(
                                grpc::make_status(
                                    grpc::status_code::resource_exhausted,
                                    "Reflection limit"));
                            co_return;
                        }
                        budget -= reply->size();
                        co_yield std::move(*reply);
                    }
                });
#else
            server.add_bidi_streaming(
                std::string(name),
                "ServerReflectionInfo",
                [this](std::span<const buffer> requests, const grpc::call_context&)
                    -> cnetmod::task<std::expected<std::vector<buffer>, grpc::status>> {
                    std::vector<buffer> responses;
                    std::size_t budget = grpc::default_max_message_bytes;
                    for (const auto& request : requests)
                    {
                        auto result = reflect_one(request);
                        if (!result)
                            co_return std::unexpected(result.error());
                        auto& reply = *result;
                        if (reply.size() > budget || responses.size() >= 128)
                            co_return std::unexpected(
                                grpc::make_status(
                                    grpc::status_code::resource_exhausted,
                                    "Reflection limit"));
                        budget -= reply.size();
                        responses.push_back(std::move(reply));
                    }
                    co_return responses;
                });
#endif
    }
};
} // namespace
#endif

auto stream_name(std::string_view path) -> std::string
{
#if defined(CNETBOOT_WITH_GRPC) && defined(CNETMOD_GRPC_NATIVE_STREAMS)
    constexpr std::string_view prefix = "/cnetboot.v1.";
    auto slash = path.rfind('/');
    if (path.starts_with(prefix) && slash > prefix.size() && slash != path.npos)
        return "/cnetboot.duplex.v1." + std::string(path.substr(prefix.size(), slash - prefix.size())) +
            "Duplex" + std::string(path.substr(slash));
#endif
    return {};
}

#if defined(CNETBOOT_WITH_GRPC) && defined(CNETMOD_GRPC_NATIVE_STREAMS)
namespace {
struct stream_metrics
{
    std::atomic_uint64_t active{}, messages{}, failed{}, cancelled{}, first_us{}, first_count{};
};
cnetboot::framework::concurrency::published_state<std::map<std::string, std::shared_ptr<stream_metrics>>>
    streams;
struct stream_target
{
    std::string path;
    http::route_params params;
    http::handler_fn handler;
    std::shared_ptr<std::vector<http::middleware_fn>> chain;
    std::shared_ptr<stream_metrics> metrics;

    auto run(http::request_context& req, std::size_t index = 0) const -> cnetmod::task<void>
    {
        if (index == chain->size())
            co_await handler(req);
        else
            co_await (*chain)[index](req, [this, &req, index] { return run(req, index + 1); });
    }
};

struct stream_session
{
    std::shared_ptr<stream_target> target;
    cnetmod::io_context& io;
    cnetmod::socket& socket;
    http::header_map headers;
    std::shared_ptr<http::request_body_stream> body;

    auto relay(grpc::stream_reader& read, const grpc::call_context& outer) const -> grpc::response_stream
    {
        auto& meter = *target->metrics;
        ++meter.active;
        struct lease
        {
            stream_metrics& meter;
            bool finished{};
            ~lease()
            {
                --meter.active;
                if (!finished)
                    ++meter.cancelled;
            }
        } guard{meter};
        bool first = true;
        for (;;)
        {
            auto input = co_await read();
            if (!input)
            {
                if (input.error().code != grpc::status_code::cancelled)
                {
                    guard.finished = true;
                    ++meter.failed;
                }
                co_yield std::unexpected(input.error());
                co_return;
            }
            if (!*input)
            {
                guard.finished = true;
                co_return;
            }
            if (body->error())
                co_return;
            if (outer.deadline_exceeded())
            {
                ++meter.failed;
                guard.finished = true;
                co_yield std::unexpected(rpc_error(504));
                co_return;
            }
            // The decoded message owns these bytes until the entire chain completes.
            auto& bytes = **input;
            std::string_view raw = bytes.empty()
                ? std::string_view{}
                : std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            http::response response(http::status::ok, http::http_version::http_2);
            http::request_context
                req(io, socket, "POST", target->path, headers, raw, response, target->params);
            req.scope().bind(std::make_shared<stream_message>());
            auto parent = std::make_shared<call>(current_call(req));
            parent->stream = body;
            if (outer.timeout.count() > 0)
                parent->deadline = outer.started + outer.timeout;
            req.scope().bind(parent);
            co_await target->run(req);
            if (body->error())
                co_return;
            if (response.status_code() >= 300 || parent->cancelled())
            {
                guard.finished = true;
                ++meter.failed;
                co_yield std::unexpected(rpc_error(parent->cancelled() ? 504 : response.status_code()));
                co_return;
            }
            auto data = std::as_bytes(std::span{response.body()});
            ++meter.messages;
            if (first)
            {
                first = false;
                ++meter.first_count;
                meter.first_us += std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - outer.started)
                                      .count();
            }
            co_yield buffer(data.begin(), data.end());
        }
    }
};
}
#endif

void finalize_streams(http::router& routes, std::vector<http::middleware_fn>& middleware)
{
#if defined(CNETBOOT_WITH_GRPC) && defined(CNETMOD_GRPC_NATIVE_STREAMS)
    auto chain = std::make_shared<std::vector<http::middleware_fn>>();
    for (auto& layer : middleware)
    {
        if (!layer)
            throw std::logic_error("Empty middleware");
        auto shared = std::make_shared<http::middleware_fn>(std::move(layer));
        layer = [shared](http::request_context& ctx, http::next_fn next) {
            return (*shared)(ctx, std::move(next));
        };
        chain->push_back(layer);
    }
    for (auto& ep : routes.endpoints())
    {
        auto entry = ep->metadata.find<std::shared_ptr<stream_target>>();
        if (!entry)
            continue;
        auto& target = **entry;
        auto match = routes.match("POST", target.path);
        if (!match || !match->handler || match->request_stream || !match->params.matched ||
            match->params.matched->pattern != target.path)
            throw std::logic_error("Invalid stream target " + target.path);
        target.params = std::move(match->params);
        target.handler = std::move(match->handler);
        target.chain = chain;
        const auto meter = std::make_shared<stream_metrics>();
        streams.update([&](auto& next) { return next.try_emplace(target.path, meter).second; });
        target.metrics = streams.read()->at(target.path);
    }
#endif
}

void mount_stream(
    http::router& routes,
    const std::string& target,
    http::endpoint_metadata meta,
    std::size_t limit)
{
#if defined(CNETBOOT_WITH_GRPC) && defined(CNETMOD_GRPC_NATIVE_STREAMS)
    auto path = stream_name(target);
    if (path.empty())
        return;
    auto entry = std::make_shared<stream_target>();
    entry->path = target;
    meta.add(entry);
    routes.stream_post(
        path,
        [path, limit, entry](http::request_context& ctx) -> cnetmod::task<void> {
            if (!entry->chain || !ctx.has_body_stream())
            {
                ctx.resp() = grpc::make_status_response(
                    grpc::make_status(
                        grpc::status_code::failed_precondition,
                        "HTTP/2 and initialized stream registry required"));
                co_return;
            }
            stream_session
                session{entry, ctx.io_ctx(), ctx.raw_socket(), ctx.headers(), ctx.share_body_stream()};
            for (auto key : {"content-length", "grpc-encoding", "grpc-accept-encoding", "grpc-timeout"})
                session.headers.erase(key);
            grpc::service_router router(grpc::server_options{.max_receive_message_bytes = limit});
            auto slash = path.rfind('/');
            router.add_duplex(
                path.substr(1, slash - 1),
                path.substr(slash + 1),
                [session = std::move(session)](grpc::stream_reader& read, const grpc::call_context& call) {
                    return session.relay(read, call);
                });
            auto handle = router.make_http_handler();
            co_await handle(ctx);
        },
        {},
        std::move(meta));
#endif
}

void record(http::router& routes, const contract& c)
{
    for (const auto& ep : routes.endpoints())
        if (auto* all = ep->metadata.find<std::shared_ptr<bindings>>())
        {
            if (std::ranges::find(**all, c.rpc_path, &contract::rpc_path) != (*all)->end())
                throw std::logic_error("duplicate RPC alias " + c.rpc_path);
            (*all)->push_back(c);
            return;
        }
}

auto install_runtime(http::router& routes, std::function<bool()> serving, bool reflect)
    -> std::shared_ptr<bindings>
{
    auto all = std::make_shared<bindings>();
    for (const auto& ep : routes.endpoints())
        if (auto* c = ep->metadata.find<contract>(); c && c->rpc_path == ep->pattern)
            all->push_back(*c);
#ifdef CNETBOOT_WITH_GRPC
    auto state = std::make_shared<runtime>(std::move(serving), reflect);
    auto handler = [state, all, dispatch = state->server.make_http_handler()](
                       http::request_context& req) -> cnetmod::task<void> {
        std::call_once(state->once, [&] { state->schema.emplace(*all); });
        co_await dispatch(req);
    };
    const auto anonymous = http::endpoint_metadata{http::allow_anonymous{}};
    auto marker = anonymous;
    marker.add(all);
    routes.post("/grpc.health.v1.Health/Check", handler, std::move(marker));
    if (reflect)
        for (auto name : {reflection::v1_service, reflection::v1alpha_service})
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
            routes.stream_post("/" + std::string(name) + "/ServerReflectionInfo", handler, {}, anonymous);
#else
            routes.post("/" + std::string(name) + "/ServerReflectionInfo", handler, anonymous);
#endif
#endif
    return all;
}

auto observe(std::string_view path) -> std::function<void(bool)>
{
#ifdef CNETBOOT_WITH_GRPC
    auto slash = path.rfind('/');
    auto item = stats.for_method(
        std::string(path.substr(1, slash - 1)),
        std::string(path.substr(slash + 1)));
    item->record_started();
    return [item, start = std::chrono::steady_clock::now()](bool failed) {
        item->record_completed(std::chrono::steady_clock::now() - start, failed);
    };
#else
    return {};
#endif
}

auto prometheus(const bindings& routes) -> std::string
{
    std::string out;
#ifdef CNETBOOT_WITH_GRPC
    for (const auto& entry : routes)
    {
        const auto* c = &entry;
        auto pos = c->rpc_path.rfind('/');
        auto service = c->rpc_path.substr(1, pos - 1), method = c->rpc_path.substr(pos + 1);
        auto labels = std::format("{{service=\"{}\",method=\"{}\"}}", service, method);
#ifdef CNETMOD_GRPC_NATIVE_STREAMS
        {
            const auto snapshot = streams.read();
            if (auto it = snapshot->find(c->rpc_path); it != snapshot->end())
            {
                const auto& m = *it->second;
                out += std::format(
                    "cnetboot_rpc_stream_active{} {}\ncnetboot_rpc_stream_messages_total{} {}\n"
                    "cnetboot_rpc_stream_failures_total{} {}\ncnetboot_rpc_stream_cancelled_total{} {}\n"
                    "cnetboot_rpc_stream_first_reply_seconds_sum{} "
                    "{}\ncnetboot_rpc_stream_first_reply_seconds_count{} {}\n",
                    labels,
                    m.active.load(),
                    labels,
                    m.messages.load(),
                    labels,
                    m.failed.load(),
                    labels,
                    m.cancelled.load(),
                    labels,
                    m.first_us.load() / 1e6,
                    labels,
                    m.first_count.load());
            }
        }
#endif
        auto sample = stats.snapshot(service, method);
        if (!sample)
            continue;
        out += std::format(
            "cnetboot_rpc_completed_total{} {}\ncnetboot_rpc_failed_total{} {}\n"
            "cnetboot_rpc_in_flight{} {}\ncnetboot_rpc_duration_seconds_sum{} {}\n"
            "cnetboot_rpc_duration_seconds_count{} {}\n",
            labels,
            sample->completed,
            labels,
            sample->failed,
            labels,
            sample->in_flight,
            labels,
            std::chrono::duration<double>(sample->latency_sum).count(),
            labels,
            sample->latency_count);
    }
#endif
    return out;
}
} // namespace cnetboot::framework::web::wire
