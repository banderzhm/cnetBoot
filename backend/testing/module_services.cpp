import std;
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
struct value_request { std::string value; };
struct value_reply { std::string value; };
struct repository { std::string current{"initial"}; };
using result = cnetmod::task<web::typed_api_result<value_reply>>;

struct service
{
    std::shared_ptr<repository> store;
    explicit service(std::shared_ptr<repository> data) : store(std::move(data)) {}
    auto read() -> result { co_return value_reply{store->current}; }
    auto erase() -> result { store->current.clear(); co_return value_reply{}; }
    auto write(const value_request& dto) -> result
    {
        store->current = dto.value;
        co_return value_reply{store->current};
    }
};

struct module_under_test : boot::service_module<module_under_test, service, repository>
{
    static constexpr std::string_view module_name{"values"};
    static void bind(boot::service_routes<service>& routes)
    {
        routes.get({.path="/value", .operation_id="ReadValue", .tag="values"}, &service::read);
        routes.post({.path="/value", .operation_id="CreateValue", .tag="values"}, &service::write);
        routes.put({.path="/value", .operation_id="ReplaceValue", .tag="values"}, &service::write);
        routes.patch({.path="/value", .operation_id="PatchValue", .tag="values"}, &service::write);
        routes.del({.path="/value", .operation_id="DeleteValue", .tag="values"}, &service::erase);
    }
};

auto run() -> int
{
    try
    {
        boot::module_test_context<module_under_test> missing;
        return 10;
    }
    catch (const std::runtime_error&) {}
    app::component_collection overrides;
    auto data = std::make_shared<repository>();
    auto fallback = [](app::component_resolver&) { return std::make_shared<repository>(); };
    boot::starters defaults{overrides};
    if (defaults.provide<repository>(fallback, {}, false)) return 1;
    if (defaults.when_present<repository, service>(fallback)) return 2;
    overrides.instance<repository>(data);
    if (defaults.provide<repository>(fallback)) return 3;
    if (!defaults.when_present<int, repository>([](app::component_resolver&) {
        return std::make_shared<int>(1);
    })) return 4;
    boot::module_test_context<module_under_test> context{std::move(overrides)};
    auto client = context.client();
    if (!client.get("/value").body.contains("initial")) return 5;
    for (std::string method : {"POST", "PUT", "PATCH"})
    {
        const auto reply = client.request(method, "/value",
            std::format(R"({{"value":"{}"}})", method), {{"Content-Type", "application/json"}});
        if (reply.status != 200 || !reply.body.contains(method) || data->current != method) return 6;
    }
    if (client.del("/value").status != 200 || !data->current.empty()) return 7;
    if (context.schema().operations().size() != 5) return 8;
    if (web::wire::enabled())
    {
        for (std::string rpc : {"CreateValue", "ReplaceValue", "PatchValue", "ReadValue", "DeleteValue"})
        {
            if (!context.proto().contains(rpc)) return 9;
            const auto payload = rpc == "ReadValue" || rpc == "DeleteValue"
                ? std::string{} : web::wire::message<value_request>{}.serialize({rpc});
            std::string frame(5, char{});
            frame[4] = static_cast<char>(payload.size());
            const auto reply = client.request("POST", web::wire::rpc_name("values", rpc), frame + payload,
                {{"Content-Type", "application/grpc"}}, true);
            if (reply.status != 200 || reply.body.size() < 5) return 11;
            const auto value = web::wire::message<value_reply>{}.parse(reply.body.substr(5));
            const auto expected = rpc == "ReadValue" ? "PatchValue" : rpc == "DeleteValue" ? "" : rpc;
            if (!value || value->value != expected || data->current != expected) return 12;
        }
    }
    return 0;
}
}

int main()
{
    cnetmod::net_init network;
    return sample::run();
}
