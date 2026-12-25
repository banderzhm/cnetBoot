
import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.crypto;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.storage.s3_object_storage;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.schema_reflect;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.payment_rails;
import cnetboot.billing.service.settlement_engine;
import cnetboot.billing.controller.billing_routes;
import cnetboot.framework.saas.async_job;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.tenant.controller.oidc_auth_routes;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace storage = cnetboot::framework::storage;
namespace billing = cnetboot::billing;
namespace tenant = cnetboot::tenant;
namespace web = cnetboot::framework::web;

class checklist
{
public:
    void check(bool condition, std::string_view label)
    {
        ++total_;
        if (!condition)
            failures_.emplace_back(label);
    }

    [[nodiscard]] auto report() const -> int
    {
        for (const auto& name : failures_)
            std::println("  FAILED: {}", name);
        std::println("framework_production_wiring: {} checks, {} failures",
            total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

[[nodiscard]] auto make_scope(std::string tenant_id) -> saas::tenant_scope
{
    auto cap = std::make_shared<saas::tenant_capsule>(
        saas::tenant_capsule{.tenant_id = std::move(tenant_id), .plan = "enterprise"});
    return *saas::tenant_scope_issuer::issue(std::move(cap));
}

void check_s3_sigv4_storage(checklist& expect)
{
    const storage::s3_storage_config cfg{
        .endpoint = "http://127.0.0.1:9000",
        .region = "us-east-1",
        .bucket = "cnetboot-prod",
        .access_key_id = "AKIAEXAMPLE",
        .secret_access_key = "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        .path_style = true,
    };

    const std::string_view payload = "sigv4-body";
    const auto signed_headers = storage::sign_aws_sigv4(
        cfg, "PUT", "/cnetboot-prod/acme/file.txt",
        std::as_bytes(std::span{payload}), "20261225T120000Z");
    expect.check(signed_headers.contains("Authorization") &&
            signed_headers.at("Authorization").starts_with("AWS4-HMAC-SHA256 Credential=AKIAEXAMPLE/20261225/us-east-1/s3/aws4_request") &&
            signed_headers.contains("x-amz-content-sha256") &&
            signed_headers.at("x-amz-date") == "20261225T120000Z",
        "AWS SigV4 produces canonical authorization and payload hash headers");

    std::vector<storage::s3_http_request> captured;
    std::map<std::string, std::vector<std::byte>, std::less<>> bucket_objects;
    storage::s3_object_storage s3{cfg,
        [&](const storage::s3_http_request& req)
            -> cnetmod::task<std::expected<storage::s3_http_response, std::string>>
        {
            captured.push_back(req);
            if (req.method == "PUT")
            {
                bucket_objects[req.url] = req.body;
                co_return storage::s3_http_response{.status_code = 200};
            }
            if (req.method == "GET")
            {
                const auto it = bucket_objects.find(req.url);
                if (it == bucket_objects.end())
                    co_return storage::s3_http_response{.status_code = 404};
                co_return storage::s3_http_response{.status_code = 200, .body = it->second};
            }
            if (req.method == "DELETE")
            {
                bucket_objects.erase(req.url);
                co_return storage::s3_http_response{.status_code = 204};
            }
            co_return storage::s3_http_response{.status_code = 400};
        }};

    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");
    const auto put = cnetmod::sync_wait(
        s3.put(acme, "exports/data.ndjson", std::as_bytes(std::span{payload}), "application/x-ndjson"));
    expect.check(put.has_value() && captured.size() == 1 &&
            captured[0].url == "http://127.0.0.1:9000/cnetboot-prod/acme/exports/data.ndjson" &&
            captured[0].headers.contains("Authorization"),
        "s3_object_storage signs PUT request under tenant prefix");

    const auto got = cnetmod::sync_wait(s3.get(acme, "exports/data.ndjson"));
    const auto cross = cnetmod::sync_wait(s3.get(globex, "exports/data.ndjson"));
    const auto traversal = cnetmod::sync_wait(s3.get(globex, "../acme/exports/data.ndjson"));
    expect.check(got.has_value() && got->size() == payload.size() &&
            !cross && cross.error() == error_code::request_not_found &&
            !traversal && traversal.error() == error_code::request_invalid_argument,
        "s3_object_storage enforces tenant isolation and rejects path traversal");
}

void check_payment_http_transport_and_oidc(checklist& expect)
{
    std::vector<billing::gateway_http_request> requests;
    billing::stripe_payment_rail stripe{billing::stripe_rail_config{
        .api_key = "sk_live_test_123",
        .webhook_secret = "whsec_test",
        .transport = [&](const billing::gateway_http_request& req)
            -> cnetmod::task<std::expected<billing::gateway_http_response, std::string>>
        {
            requests.push_back(req);
            if (req.url.ends_with("/checkout/sessions"))
                co_return billing::gateway_http_response{200, R"({"id":"cs_real_1","url":"https://checkout.stripe.com/c/pay/cs_real_1"})"};
            co_return billing::gateway_http_response{200, R"({"id":"re_real_1","status":"succeeded"})"};
        },
    }};

    const auto co_res = cnetmod::sync_wait(stripe.create_checkout({
        .invoice_id = "inv-1",
        .tenant_id = "acme",
        .description = "Pro",
        .amount = {.minor = 1900, .currency = "USD"},
        .return_url = "https://app.test/ok",
        .idempotency_key = "idem-http-1",
    }));
    expect.check(co_res.has_value() && co_res->external_payment_id == "cs_real_1" &&
            requests.size() == 1 &&
            requests[0].headers.at("Authorization") == "Bearer sk_live_test_123" &&
            requests[0].headers.at("Idempotency-Key") == "idem-http-1",
        "stripe_payment_rail sends Bearer auth + Idempotency-Key over HTTP transport");

    const auto ref_res = cnetmod::sync_wait(stripe.create_refund({
        .refund_id = "ref-1",
        .invoice_id = "inv-1",
        .external_payment_id = "pi_1",
        .amount = {.minor = 500, .currency = "USD"},
        .reason = "requested_by_customer",
        .idempotency_key = "ref-idem-1",
    }));
    expect.check(ref_res.has_value() && ref_res->external_refund_id == "re_real_1" &&
            ref_res->settled_immediately,
        "stripe_payment_rail parses synchronous refund receipt from HTTP transport");

    // OIDC CSRF state store + OpenAPI registration.
    tenant::oidc_state_store states;
    const auto s1 = states.issue("feishu");
    expect.check(!states.consume("github", s1) && states.consume("feishu", s1) &&
            !states.consume("feishu", s1),
        "OIDC state store binds provider and enforces single-use CSRF consumption");

    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    tenant::declare_oidc_auth_routes(router, {
        .providers = {{"feishu", {.name = "feishu", .authorize_url = "https://open.feishu.cn/auth", .client_id = "cli_1", .redirect_uri = "https://app.test/cb"}}},
        .workspaces = std::make_shared<saas::workspace_directory>(),
        .openapi = openapi,
    });
    const auto spec_json =
        cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(spec_json.contains("\"/api/v1/auth/oidc/{provider}/authorize\"") &&
            spec_json.contains("\"/api/v1/auth/oidc/{provider}/callback\""),
        "OIDC/SSO routes register cleanly in OpenAPI 3.1");

    // Verify RBAC required_permissions metadata on all tenant & billing control routes.
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    auto rails = std::make_shared<billing::payment_rail_registry>();
    auto engine = std::make_shared<billing::billing_engine>(*rails, capsules.get());
    tenant::declare_tenant_control_routes(router, {
        .capsules = capsules,
        .api_keys = std::make_shared<tenant::api_key_store>(),
        .webhooks = std::make_shared<tenant::webhook_dispatcher>(tenant::webhook_transport{}),
        .workspaces = std::make_shared<saas::workspace_directory>(),
        .jobs = std::make_shared<saas::async_job_runner>(),
        .openapi = openapi,
    });
    billing::declare_billing_routes(router, {
        .capsules = capsules,
        .rails = rails,
        .engine = engine,
        .openapi = openapi,
    });

    auto has_perm = [&](cnetmod::http::http_method method, std::string_view pattern,
                        std::string_view expected_perm) -> bool
    {
        for (const auto& ep : router.endpoints())
        {
            if (ep->method != method || ep->pattern != pattern)
                continue;
            const auto* perms = ep->metadata.find<cnetmod::http::required_permissions>();
            return perms != nullptr &&
                std::ranges::contains(perms->all_of, std::string{expected_perm});
        }
        return false;
    };

    expect.check(has_perm(cnetmod::http::http_method::POST, "/api/v1/saas/api-keys", "saas:apikey:create") &&
            has_perm(cnetmod::http::http_method::DELETE_, "/api/v1/saas/api-keys/:id", "saas:apikey:delete") &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/saas/webhooks", "saas:webhook:create") &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/saas/workspaces/invites", "saas:workspace:invite") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/saas/jobs/:id", "saas:job:read") &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/billing/checkout", "billing:checkout:create") &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/billing/refunds", "billing:refund:create") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/billing/invoices/:id", "billing:invoice:read"),
        "every tenant and billing control-plane route enforces RBAC required_permissions");
}

struct demo_create_req
{
    std::string name;
    std::int64_t quota{};
    std::optional<std::string> note;
    std::vector<std::string> tags;
};

struct demo_create_resp
{
    std::uint64_t id{};
    bool active{true};
    std::string name;
};

void check_schema_reflection_and_crypto(checklist& expect)
{
    namespace crypto = cnetboot::framework::crypto;

    // 1. Unified BoringSSL crypto primitives
    expect.check(
        crypto::sha256_hex("abc") ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "crypto::sha256_hex matches NIST test vector");
    expect.check(
        crypto::hmac_sha256_hex("key", "The quick brown fox jumps over the lazy dog") ==
            "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        "crypto::hmac_sha256_hex matches RFC 2104 test vector");

    const std::vector<std::uint8_t> raw{'c', 'n', 'e', 't', 'B', 'o', 'o', 't'};
    const auto b64 = crypto::base64_encode(raw);
    const auto decoded = crypto::base64_decode(b64);
    expect.check(b64 == "Y25ldEJvb3Q=" && decoded && *decoded == raw,
        "crypto::base64_encode/decode round-trips cleanly");

    // 2. Compile-time OpenAPI 3.1 schema reflection via api_router
    cnetmod::http::router routes;
    auto openapi = std::make_shared<web::openapi_builder>();
    web::api_router api{routes, openapi};

    api.post_json<demo_create_req>(
        {.path = "/api/v1/demo/items",
         .summary = "Create demo item",
         .operation_id = "createDemoItem",
         .tag = "demo",
         .permission = "demo:item:create"},
        [](cnetmod::http::request_context&, const demo_create_req& req)
            -> cnetmod::task<web::typed_api_result<demo_create_resp>>
        {
            co_return demo_create_resp{.id = 1, .active = true, .name = req.name};
        });

    auto str_of = [](const cnetmod::json::document& node) -> std::string
    {
        return cnetmod::json::from_document<std::string>(node).value_or("");
    };

    const auto doc = openapi->build_document();
    const auto& post_op = doc["paths"]["/api/v1/demo/items"]["post"];
    const auto& req_schema =
        post_op["requestBody"]["content"]["application/json"]["schema"];
    const auto& resp_schema =
        post_op["responses"]["200"]["content"]["application/json"]["schema"];

    expect.check(str_of(req_schema["type"]) == "object" &&
            str_of(req_schema["properties"]["name"]["type"]) == "string" &&
            str_of(req_schema["properties"]["quota"]["type"]) == "integer" &&
            str_of(req_schema["properties"]["note"]["type"]) == "string" &&
            str_of(req_schema["properties"]["tags"]["type"]) == "array" &&
            str_of(req_schema["properties"]["tags"]["items"]["type"]) == "string",
        "api_router reflects requestBody JSON Schema from C++23 aggregate DTO");

    // Optional field 'note' must NOT appear in required, while name/quota/tags MUST.
    bool has_name = false;
    bool has_quota = false;
    bool has_tags = false;
    bool has_note = false;
    for (const auto& entry : req_schema["required"].get_array())
    {
        const auto s = str_of(entry);
        if (s == "name") has_name = true;
        if (s == "quota") has_quota = true;
        if (s == "tags") has_tags = true;
        if (s == "note") has_note = true;
    }
    expect.check(has_name && has_quota && has_tags && !has_note,
        "schema_reflect marks only non-optional fields as required");

    expect.check(str_of(resp_schema["type"]) == "object" &&
            str_of(resp_schema["properties"]["id"]["type"]) == "integer" &&
            str_of(resp_schema["properties"]["active"]["type"]) == "boolean" &&
            str_of(resp_schema["properties"]["name"]["type"]) == "string",
        "api_router reflects 200 response JSON Schema from coroutine typed_api_result<T>");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_s3_sigv4_storage(expect);
    check_payment_http_transport_and_oidc(expect);
    check_schema_reflection_and_crypto(expect);
    return expect.report();
}
