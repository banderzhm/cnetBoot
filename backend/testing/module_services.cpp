import std;
import cnetmod.protocol.http;
import cnetmod.protocol.http.semantics;
import cnetmod.core.socket;
import cnetmod.io.io_context;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.pagination;
import cnetboot.framework.web.resource_engine;
import cnetmod.application;
import cnetmod.core.net_init;
import cnetmod.coro.task;
import cnetboot.bootstrap.kernel;
import cnetboot.bootstrap.static_application;
import cnetboot.bootstrap.module_test_context;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.test_client;
import cnetboot.framework.web.wire;

namespace sample {
namespace boot = cnetboot::bootstrap;
namespace web = cnetboot::framework::web;
namespace app = cnetmod::application;
struct value_request
{
    std::string value;
};
struct value_reply
{
    std::string value;
};
struct repository
{
    std::string current{"initial"};
};
using result = cnetmod::task<web::typed_api_result<value_reply>>;

struct service
{
    std::shared_ptr<repository> store;
    explicit service(std::shared_ptr<repository> data)
        : store(std::move(data))
    {}
    auto read() -> result
    {
        co_return value_reply{store->current};
    }
    auto erase() -> result
    {
        store->current.clear();
        co_return value_reply{};
    }
    auto write(const value_request& dto) -> result
    {
        store->current = dto.value;
        co_return value_reply{store->current};
    }
};

struct module_under_test : boot::module<module_under_test, boot::inject<service, repository>>
{
    static constexpr std::string_view module_name{"values"};
    static void bind(boot::module_builder& module)
    {
        auto routes = module.service<service>();
        routes.get({.path = "/value", .operation_id = "ReadValue", .tag = "values"}, &service::read);
        routes.post({.path = "/value", .operation_id = "CreateValue", .tag = "values"}, &service::write);
        routes.put({.path = "/value", .operation_id = "ReplaceValue", .tag = "values"}, &service::write);
        routes.patch({.path = "/value", .operation_id = "PatchValue", .tag = "values"}, &service::write);
        routes.del({.path = "/value", .operation_id = "DeleteValue", .tag = "values"}, &service::erase);
    }
};

struct status_service
{
    auto status() -> result
    {
        co_return value_reply{"ready"};
    }
};

struct multi_module : boot::module<multi_module, boot::inject<service, repository>, status_service>
{
    static constexpr std::string_view module_name{"multi"};
    static void bind(boot::module_builder& routes)
    {
        routes.service<service>()
            .post<&service::write>("/values/write")
            .get<&service::read>("/values/read");
        routes
            .scoped_service<service>([](const app::component_container& di) {
                return
                    [data = di.shared<repository>()](const cnetmod::http::request_context&)
                        -> std::expected<std::unique_ptr<service>, cnetboot::framework::error::error_code> {
                        return std::make_unique<service>(data);
                    };
            })
            .get<&service::read>("/values/scoped");
        routes.service<status_service>()
            .get<&status_service::status>(
                {.path = "/values/status",
                    .summary = "Read current status",
                    .permission = "values:status:read"})
            .get<&status_service::status>(
                {.path = "/values/health",
                    .summary = "Health check",
                    .operation_id = "CheckHealth",
                    .tag = "Monitor",
                    .rpc_operation = "Probe"});
    }
};

// Optional in-process benchmark. Exclude socket I/O, route lookup and startup.
// Use a fresh request and response for each invocation of the registered handler.
auto bench_status(bool rpc, int iterations) -> cnetmod::task<double>
{
    namespace http = cnetmod::http;
    http::router router;
    web::service_api routes{web::api_router{router}, std::make_shared<status_service>()};
    routes.get<&status_service::status>("/values/status");
    auto io = cnetmod::make_io_context();
    cnetmod::socket peer;
    const std::string_view verb = rpc ? "POST" : "GET";
    const std::string_view path = rpc ? "/cnetboot.v1.ValuesService/GetValuesStatus" : "/values/status";
    auto matched = router.match(verb, path);
    if (!matched || !matched->handler)
        throw std::runtime_error{"Missing benchmark route"};
    http::header_map headers;
    if (rpc)
        headers["Content-Type"] = "application/grpc";
    std::string payload(rpc ? 5 : 0, char{});
    using clock = std::chrono::steady_clock;
    const auto start = clock::now();
    for (int i = 0; i < iterations; ++i)
    {
        http::response response;
        if (rpc)
            response.set_version(http::http_version::http_2);
        auto params = matched->params;
        http::request_context request{*io, peer, verb, path, headers, payload, response, std::move(params)};
        co_await matched->handler(request);
        if (response.status_code() != 200 || !std::string_view{response.body()}.contains("ready"))
            throw std::runtime_error{"Invalid benchmark response"};
    }
    co_return std::chrono::duration<double, std::nano>(clock::now() - start).count() / iterations;
}

struct lifetime_service
{
    std::weak_ptr<lifetime_service> self;
    auto owners() const -> result
    {
        co_return value_reply{std::to_string(self.use_count())};
    }
};

auto check_lifetime() -> int
{
    std::weak_ptr<lifetime_service> weak;
    {
        cnetmod::http::router router;
        {
            auto owner = std::make_shared<lifetime_service>();
            owner->self = weak = owner;
            web::service_api{web::api_router{router}, owner}.get<&lifetime_service::owners>(
                "/lifetime/owners");
        }
        const auto retained = weak.use_count();
        if (!retained)
            return 50;
        web::test_client client{router};
        auto response = client.get("/lifetime/owners");
        if (response.status != 200 || !response.body.contains(std::to_string(retained)))
            return 51;
    }
    if (!weak.expired())
        return 52;
    return 0;
}

auto check_multi() -> int
{
    cnetmod::http::router offline;
    auto schema = std::make_shared<web::openapi_builder>();
    multi_module{}.declare_offline_contract({offline, schema});
    app::component_collection components;
    auto repo = std::make_shared<repository>();
    components.instance<repository>(repo);
    boot::module_test_context<multi_module> test{std::move(components)};
    auto client = test.client();
    if (test.schema().operations().size() != 5 || schema->operations().size() != 5 ||
        test.proto() != web::wire::export_proto(offline))
        return 30;
    for (const auto* spec : {&test.schema(), &std::as_const(*schema)})
    {
        const auto& ops = spec->operations();
        auto status = std::ranges::find(ops, "/values/status", &web::openapi_operation::path);
        auto health = std::ranges::find(ops, "/values/health", &web::openapi_operation::path);
        if (status == ops.end() || status->summary != "Read current status" ||
            status->operation_id != "Get_values_status" ||
            status->tags != std::vector<std::string>{"values"} ||
            status->permission != "values:status:read")
            return 34;
        if (health == ops.end() || health->operation_id != "CheckHealth" ||
            health->tags != std::vector<std::string>{"Monitor"})
            return 35;
        if (web::wire::enabled() &&
            (status->rpc_path != "/cnetboot.v1.ValuesService/GetValuesStatus" ||
                health->rpc_path != "/cnetboot.v1.MonitorService/Probe"))
            return 36;
    }
    if (web::wire::enabled())
    {
        for (const auto* path :
            {"/cnetboot.v1.ValuesService/GetValuesStatus", "/cnetboot.v1.MonitorService/Probe"})
        {
            const auto response = client.request(
                "POST",
                path,
                std::string(5, char{}),
                {{"Content-Type", "application/grpc"}},
                true);
            if (response.status != 200 || response.body.size() < 5)
                return 37;
            auto parsed = web::wire::message<value_reply>{}.parse(response.body.substr(5));
            if (!parsed || parsed->value != "ready")
                return 38;
        }
    }
    if (!client.get("/values/status").body.contains("ready"))
        return 31;
    if (client
            .request("POST", "/values/write", R"({"value":"new"})", {{"Content-Type", "application/json"}})
            .status != 200)
        return 32;
    if (!client.get("/values/scoped").body.contains("new"))
        return 39;
    if (!client.get("/values/read").body.contains("new") || repo->current != "new")
        return 33;
    return 0;
}

struct lookup_service
{
    using scope = cnetboot::framework::saas::tenant_scope;
    auto read(std::int64_t id) const -> result
    {
        co_return value_reply{std::to_string(id)};
    }
    auto remove(const scope& tenant, std::string_view key) const -> result
    {
        co_return value_reply{std::format("{}:{}", tenant.tenant_id(), key)};
    }
    auto write(std::string_view category, const value_request& request) -> result
    {
        co_return value_reply{std::format("{}:{}", category, request.value)};
    }
};

auto check_arguments() -> int
{
    cnetmod::http::router router;
    auto tenants = std::make_shared<cnetboot::framework::saas::tenant_capsule_store>();
    tenants->put({.tenant_id = "default", .plan = "pro"});
    web::service_api routes{web::api_router{router, {}, tenants}, std::make_shared<lookup_service>()};
    routes
        .get(
            {.path = "/lookup/:id/detail",
                .summary = "Read by ID",
                .operation_id = "Read",
                .tag = "lookup"},
            &lookup_service::read)
        .del(
            {.path = "/lookup",
                .summary = "Delete a key",
                .parameters = {{.name = "key", .required = true}}},
            &lookup_service::remove)
        .post({.path = "/lookup/:category", .summary = "Write to a category"}, &lookup_service::write);
    web::test_client client{router};
    if (!client.get("/lookup/123/detail").body.contains("123") ||
        client.get("/lookup/bad/detail").status != 400)
        return 41;
    if (!client.del("/lookup?key=photo%20A").body.contains("default:photo A") ||
        client.del("/lookup").status != 400)
        return 42;
    if (!client
            .request("POST", "/lookup/photos", R"({"value":"A"})", {{"Content-Type", "application/json"}})
            .body.contains("photos:A"))
        return 43;
    if (web::wire::enabled())
    {
        auto payload = web::wire::encode({{1, std::string{"123"}}});
        std::string frame(5, char{});
        frame[4] = static_cast<char>(payload.size());
        auto reply = client.request(
            "POST",
            "/cnetboot.v1.LookupService/Read",
            frame + payload,
            {{"Content-Type", "application/grpc"}},
            true);
        if (reply.status != 200 || reply.body.size() < 5)
            return 44;
        auto read = web::wire::message<value_reply>{}.parse(reply.body.substr(5));
        if (!read || read->value != "123")
            return 45;
    }
    try
    {
        routes.get({.path = "/lookup/:id/:extra"}, &lookup_service::read);
        return 46;
    }
    catch (const std::invalid_argument&)
    {}
    return 0;
}

using page_request = cnetboot::framework::pagination::page_request;
struct sample_store
{
    std::string value;
    auto create(const value_request& body, int actor) -> result
    {
        value = std::format("{}:{}", actor, body.value);
        co_return value_reply{value};
    }
    auto read(std::uint64_t id) -> result
    {
        co_return value_reply{std::format("{}:{}", id, value)};
    }
    auto update(std::uint64_t id, const value_request& body, int actor) -> result
    {
        value = std::format("{}:{}:{}", actor, id, body.value);
        co_return value_reply{value};
    }
    auto remove(std::uint64_t, int) -> cnetmod::task<web::typed_api_result<void>>
    {
        value.clear();
        co_return {};
    }
    auto page(page_request request, std::string_view filter) -> result
    {
        co_return value_reply{std::format("{}:{}:{}", request.page, request.page_size, filter)};
    }
    auto list(const std::pair<page_request, std::string>& query) -> result
    {
        co_return co_await page(query.first, query.second);
    }
};

struct sample_resource
{
    using body = value_request;
    using item = value_reply;
    using page = value_reply;
    static constexpr auto name = "Entry";
    static constexpr auto path = "/entries";
    static constexpr auto tag = "sample";
    static constexpr auto permissions = "sample:entry";
    static constexpr auto filter = "category";
    static constexpr auto create_summary = "Create entry";
    static constexpr auto list_summary = "List entries";
    static constexpr auto read_summary = "Read entry";
    static constexpr auto update_summary = "Update entry";
    static constexpr auto delete_summary = "Delete entry";
    static constexpr auto insert = &sample_store::create;
    static constexpr auto select = &sample_store::list;
    static constexpr auto find = &sample_store::read;
    static constexpr auto update = &sample_store::update;
    static constexpr auto erase = &sample_store::remove;
    static auto service(sample_store& store) -> sample_store&
    {
        return store;
    }
    static auto actor(cnetmod::http::request_context&)
    {
        return 7;
    }
    static auto create(const body& value)
    {
        return value;
    }
    static auto patch(const body& value)
    {
        return value;
    }
    static auto query(page_request p, std::string key)
    {
        return std::pair{p, std::move(key)};
    }
    static auto project(const item& value)
    {
        return value;
    }
    static auto project_page(const page& value)
    {
        return value;
    }
};

auto check_scoped_routes() -> int
{
    using code = cnetboot::framework::error::error_code;
    cnetmod::http::router router;
    web::api_router api{router, {}};
    auto store = std::make_shared<sample_store>();
    bool deny = false;
    auto resolve =
        [&](const cnetmod::http::request_context&) -> std::expected<std::shared_ptr<sample_store>, code> {
        if (deny)
            return std::unexpected{code::upstream_unavailable};
        return store;
    };
    web::service_api<sample_store>::scoped(api, resolve)
        .crud<sample_resource>()
        .page<value_reply>({.path = "/search", .summary = "Search entries"}, "keyword", std::identity{});
    auto shared_repo = std::make_shared<repository>();
    auto per_request =
        [shared_repo](
            const cnetmod::http::request_context&) -> std::expected<std::unique_ptr<service>, code> {
        return std::make_unique<service>(shared_repo);
    };
    web::service_api<service>::scoped(api, per_request)
        .get<&service::read>("/scoped/read")
        .post<&service::write>("/scoped/write");
    web::test_client client{router};
    const cnetmod::http::header_map json{{"Content-Type", "application/json"}};
    if (client.request("POST", "/scoped/write", R"({"value":"scoped"})", json).status != 200 ||
        !client.get("/scoped/read").body.contains("scoped"))
        return 28;
    if (!client.request("POST", "/entries", R"({"value":"a"})", json).body.contains("7:a"))
        return 20;
    if (!client.get("/entries/9").body.contains("9:7:a"))
        return 21;
    if (!client.request("PATCH", "/entries/9", R"({"value":"b"})", json).body.contains("7:9:b"))
        return 22;
    if (!client.get("/entries?page=2&page_size=5&category=test").body.contains("2:5:test"))
        return 23;
    if (!client.get("/search?page=3&page_size=8&keyword=a%20b").body.contains("3:8:a b"))
        return 24;
    if (client.del("/entries/bad").status != 400 || store->value.empty())
        return 25;
    deny = true;
    if (client.del("/entries/9").status < 500 || store->value.empty())
        return 26;
    deny = false;
    if (client.del("/entries/9").status != 200 || !store->value.empty())
        return 27;
    return 0;
}

auto run() -> int
{
    try
    {
        boot::module_test_context<module_under_test> missing;
        return 10;
    }
    catch (const std::runtime_error&)
    {}
    app::component_collection overrides;
    auto data = std::make_shared<repository>();
    auto fallback = [](app::component_resolver&) {
        return std::make_shared<repository>();
    };
    boot::starters defaults{overrides};
    if (defaults.provide<repository>(fallback, {}, false))
        return 1;
    if (defaults.when_present<repository, service>(fallback))
        return 2;
    overrides.instance<repository>(data);
    if (defaults.provide<repository>(fallback))
        return 3;
    if (!defaults.when_present<int, repository>(
            [](app::component_resolver&) { return std::make_shared<int>(1); }))
        return 4;
    boot::module_test_context<module_under_test> context{std::move(overrides)};
    auto client = context.client();
    if (!client.get("/value").body.contains("initial"))
        return 5;
    for (std::string method : {"POST", "PUT", "PATCH"})
    {
        const auto reply = client.request(
            method,
            "/value",
            std::format(R"({{"value":"{}"}})", method),
            {{"Content-Type", "application/json"}});
        if (reply.status != 200 || !reply.body.contains(method) || data->current != method)
            return 6;
    }
    if (client.del("/value").status != 200 || !data->current.empty())
        return 7;
    if (context.schema().operations().size() != 5)
        return 8;
    if (web::wire::enabled())
    {
        for (std::string rpc : {"CreateValue", "ReplaceValue", "PatchValue", "ReadValue", "DeleteValue"})
        {
            if (!context.proto().contains(rpc))
                return 9;
            const auto payload = rpc == "ReadValue" || rpc == "DeleteValue"
                ? std::string{}
                : web::wire::message<value_request>{}.serialize({rpc});
            std::string frame(5, char{});
            frame[4] = static_cast<char>(payload.size());
            const auto reply = client.request(
                "POST",
                web::wire::rpc_name("values", rpc),
                frame + payload,
                {{"Content-Type", "application/grpc"}},
                true);
            if (reply.status != 200 || reply.body.size() < 5)
                return 11;
            const auto value = web::wire::message<value_reply>{}.parse(reply.body.substr(5));
            const auto expected = rpc == "ReadValue" ? "PatchValue" : rpc == "DeleteValue" ? "" : rpc;
            if (!value || value->value != expected || data->current != expected)
                return 12;
        }
    }
    return 0;
}
}

int main(int argc, char** argv)
{
    cnetmod::net_init network;
    if (argc == 2 && std::string_view{argv[1]} == "--bench-bind")
    {
        for (bool rpc : {false, true})
        {
            if (rpc && !sample::web::wire::enabled())
                continue;
            (void)cnetmod::sync_wait(sample::bench_status(rpc, 5000));
            std::println(
                "{} {:.2f} ns",
                rpc ? "grpc" : "http",
                cnetmod::sync_wait(sample::bench_status(rpc, 100000)));
        }
        return 0;
    }
    if (int status = sample::check_lifetime())
        return status;
    if (int status = sample::check_arguments())
        return status;
    if (int status = sample::check_multi())
        return status;
    if (int status = sample::check_scoped_routes())
        return status;
    return sample::run();
}
