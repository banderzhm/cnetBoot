import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.bootstrap.http_kernel;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;

/**
 * @brief Pure-HTTP minimal application test.
 *
 * Linked via `cnetboot_application(... MODULES http)` which links ONLY
 * `cnetboot::http_kernel` (ZERO MySQL, ZERO Redis, ZERO ORM, ZERO MQ,
 * ZERO Platform, ZERO business modules).
 */
namespace cnetboot_minimal_http_test {

struct greeting_response
{
    std::string message;
    std::string plan;
};

} // namespace cnetboot_minimal_http_test

auto main() -> int
{
    using cnetboot_minimal_http_test::greeting_response;
    cnetboot::bootstrap::http_kernel_app app{{
        .title = "Minimal HTTP Service",
        .version = "1.0.0",
        .default_tenant_id = "default",
        .default_plan = "edge",
    }};

    app.api().get({
            .path = "/api/v1/hello/:name",
            .summary = "Minimal typed greeting",
            .operation_id = "getHello",
            .tag = "minimal",
            .is_anonymous = true,
        },
        [](const cnetboot::framework::saas::tenant_scope& scope,
           const cnetmod::http::request_context& req)
            -> cnetmod::task<cnetboot::framework::web::typed_api_result<greeting_response>>
        {
            co_return greeting_response{
                .message = std::format("hello {}", req.param("name")),
                .plan = scope.capsule().plan,
            };
        });

    auto client = app.make_test_client();
    const auto resp = client.get("/api/v1/hello/cnetboot");
    if (resp.status != 200)
    {
        std::println("FAIL: expected 200, got {}", resp.status);
        return 1;
    }

    const auto doc = resp.json();
    if (!doc || !resp.body.contains("hello cnetboot") || !resp.body.contains("edge"))
    {
        std::println("FAIL: unexpected response body: {}", resp.body);
        return 1;
    }

    const auto spec_json =
        cnetmod::json::write_document(app.openapi()->build_document()).value_or("");
    if (!spec_json.contains("/api/v1/hello/{name}"))
    {
        std::println("FAIL: OpenAPI 3.1 document missing /api/v1/hello/{{name}}");
        return 1;
    }

    app.drain().begin_drain();
    if (!app.drain().wait_drained(std::chrono::milliseconds{50}))
    {
        std::println("FAIL: graceful drain did not complete");
        return 1;
    }

    std::println("cnetboot_minimal_http_app_test: PASS (pure HTTP kernel, zero DB/Redis/ORM/Platform)");
    return 0;
}
