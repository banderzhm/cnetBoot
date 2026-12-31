#include <cnetmod/orm.hpp>

import std;
import cnetboot.tenant.service.job_service;
import cnetboot.billing.service.billing_service;
import cnetboot.tenant.controller.workspace_controller;
import cnetboot.tenant.controller.api_key_controller;
import cnetboot.tenant.controller.file_controller;
import cnetboot.tenant.controller.job_controller;
import cnetboot.tenant.controller.webhook_controller;
import cnetboot.tenant.service.workspace_service;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware;
import cnetboot.ai.domain.llm_contract;
import cnetboot.ai.service.llm_service;
import cnetboot.ai.service.metered_llm_service;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.crypto;
import cnetboot.framework.db.transient_retry;
import cnetboot.framework.error;
import cnetboot.framework.health.preflight;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.pagination;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.hierarchy_orm_bridge;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.sql_debug;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.storage.path_guard;
import cnetboot.framework.storage.s3_object_storage;
import cnetboot.framework.tenant;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.framework.web.query;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.schema_reflect;
import cnetboot.framework.web.test_client;
import cnetboot.framework.web.wire;
import cnetboot.framework.web.trace_debug;
import cnetboot.framework.web.ts_sdk_emitter;
import cnetboot.framework.web.validation;
import cnetboot.framework.security.permission_sync;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.payment_rails;
import cnetboot.billing.service.settlement_engine;
import cnetboot.billing.controller.billing_controller;
import cnetboot.framework.saas.async_job;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.mapper.api_key_mapper;
import cnetboot.tenant.mapper.invite_mapper;
import cnetboot.tenant.service.file_service;
import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.service.webhook_resource_store;
import cnetboot.tenant.service.webhook_resource_service;
import cnetboot.tenant.controller.tenant_control_controller;
import cnetboot.tenant.controller.oidc_auth_controller;
import cnetboot.tenant.service.oidc_auth_service;

namespace test_models {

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

struct demo_flag_record
{
    std::uint64_t id{};
    std::string tenant_id;
    std::string key;
    bool enabled{false};
    std::optional<std::string> note;
    std::string secret_hash;
};

struct demo_stats_resp
{
    std::int64_t total_flags{};
    std::int64_t enabled_flags{};
};

struct demo_approve_req
{
    std::string reason;
    std::optional<bool> force;
};

struct demo_approve_resp
{
    std::uint64_t id{};
    bool approved{true};
};

struct validated_signup_req
{
    std::string email;
    std::int64_t seats{};

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.email("email", email).range("seats", seats, 1, 1000);
    }
};

struct pyramid_order_record
{
    std::uint64_t id{};
    std::int64_t tenant_id{};
    std::int64_t dept_id{};
    std::int64_t owner_id{};
    std::string status{"open"};
};

} // namespace test_models

CNETMOD_MODEL(
    test_models::pyramid_order_record,
    "pyramid_order",
    CNETMOD_FIELD(id, "id", bigint, PK | AUTO_INC),
    CNETMOD_FIELD(tenant_id, "tenant_id", bigint, TENANT_ID),
    CNETMOD_FIELD(dept_id, "dept_id", bigint, DATA_PARTITION),
    CNETMOD_FIELD(owner_id, "owner_id", bigint, DATA_OWNER),
    CNETMOD_FIELD(status, "status", varchar))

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
        std::println("framework_production_wiring: {} checks, {} failures", total_, failures_.size());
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
        cfg,
        "PUT",
        "/cnetboot-prod/acme/file.txt",
        std::as_bytes(std::span{payload}),
        "20261225T120000Z");
    expect.check(
        signed_headers.contains("Authorization") &&
            signed_headers.at("Authorization")
                .starts_with(
                    "AWS4-HMAC-SHA256 Credential=AKIAEXAMPLE/20261225/us-east-1/s3/aws4_request") &&
            signed_headers.contains("x-amz-content-sha256") &&
            signed_headers.at("x-amz-date") == "20261225T120000Z",
        "AWS SigV4 produces canonical authorization and payload hash headers");

    std::vector<storage::s3_http_request> captured;
    std::map<std::string, std::vector<std::byte>, std::less<>> bucket_objects;
    storage::s3_object_storage s3{
        cfg,
        [&](const storage::s3_http_request& req)
            -> cnetmod::task<std::expected<storage::s3_http_response, std::string>> {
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
        }
    };

    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");
    const auto put = cnetmod::sync_wait(
        s3.put(acme, "exports/data.ndjson", std::as_bytes(std::span{payload}), "application/x-ndjson"));
    expect.check(
        put.has_value() && captured.size() == 1 &&
            captured[0].url == "http://127.0.0.1:9000/cnetboot-prod/acme/exports/data.ndjson" &&
            captured[0].headers.contains("Authorization"),
        "s3_object_storage signs PUT request under tenant prefix");

    const auto got = cnetmod::sync_wait(s3.get(acme, "exports/data.ndjson"));
    const auto cross = cnetmod::sync_wait(s3.get(globex, "exports/data.ndjson"));
    const auto traversal = cnetmod::sync_wait(s3.get(globex, "../acme/exports/data.ndjson"));
    expect.check(
        got.has_value() && got->size() == payload.size() && !cross &&
            cross.error() == error_code::request_not_found && !traversal &&
            traversal.error() == error_code::request_invalid_argument,
        "s3_object_storage enforces tenant isolation and rejects path traversal");
}

void check_payment_http_transport_and_oidc(checklist& expect)
{
    std::vector<billing::gateway_http_request> requests;
    billing::stripe_payment_rail stripe{billing::stripe_rail_config{
        .api_key = "sk_live_test_123",
        .webhook_secret = "whsec_test",
        .transport = [&](const billing::gateway_http_request& req)
            -> cnetmod::task<std::expected<billing::gateway_http_response, std::string>> {
            requests.push_back(req);
            if (req.url.ends_with("/checkout/sessions"))
                co_return billing::gateway_http_response{
                    200,
                    R"({"id":"cs_real_1","url":"https://checkout.stripe.com/c/pay/cs_real_1"})"
                };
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
    expect.check(
        co_res.has_value() && co_res->external_payment_id == "cs_real_1" && requests.size() == 1 &&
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
    expect.check(
        ref_res.has_value() && ref_res->external_refund_id == "re_real_1" && ref_res->settled_immediately,
        "stripe_payment_rail parses synchronous refund receipt from HTTP transport");

    // OIDC CSRF state store + OpenAPI registration.
    tenant::oidc_state_store states;
    const auto s1 = cnetmod::sync_wait(states.issue("feishu"));
    expect.check(
        !cnetmod::sync_wait(states.consume("github", s1)) &&
            cnetmod::sync_wait(states.consume("feishu", s1)) &&
            !cnetmod::sync_wait(states.consume("feishu", s1)),
        "OIDC state store binds provider and enforces single-use CSRF consumption");

    const auto shared_state = cnetmod::sync_wait(states.issue("feishu"));
    std::atomic_int successes{};
    std::barrier race{4};
    {
        std::vector<std::jthread> workers;
        for (int i = 0; i < 4; ++i)
            workers.emplace_back([&] {
                race.arrive_and_wait();
                if (cnetmod::sync_wait(states.consume("feishu", shared_state)))
                    ++successes;
            });
    }
    expect.check(successes == 1, "only one concurrent callback consumes the pending state");

    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    std::map<std::string, tenant::oidc_provider_config, std::less<>> providers = {
        {"feishu",
            {.name = "feishu",
                .authorize_url = "https://open.feishu.cn/auth",
                .client_id = "cli_1",
                .redirect_uri = "https://app.test/cb"}}
    };
    auto oidc = std::make_shared<tenant::oidc_auth_service>(
        std::move(providers),
        std::make_shared<saas::workspace_directory>(),
        tenant::oidc_code_exchanger{});
    const auto redirect = cnetmod::sync_wait(oidc->authorize("feishu"));
    expect.check(
        redirect && redirect->authorizeUrl.contains(redirect->state) &&
            !cnetmod::sync_wait(oidc->authorize("missing")),
        "OIDC service resolves configured providers and issues state");
    tenant::bind_oidc({{router, openapi}, oidc});
    const auto spec_json = cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(
        spec_json.contains("\"/api/v1/auth/oidc/{provider}/authorize\"") &&
            spec_json.contains("\"/api/v1/auth/oidc/{provider}/callback\""),
        "OIDC/SSO routes register cleanly in OpenAPI 3.1");

    // Verify RBAC required_permissions metadata on all tenant & billing control routes.
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    auto rails = std::make_shared<billing::payment_rail_registry>();
    auto engine = std::make_shared<billing::billing_engine>(*rails, capsules.get());
    {
        web::api_router api{router, openapi, capsules};
        tenant::bind_api_key(
            {api,
                std::make_shared<cnetboot::tenant::api_key_service>(
                    std::make_shared<cnetboot::tenant::api_key_store>())});
        tenant::bind_webhook(
            {api,
                std::make_shared<cnetboot::tenant::webhook_resource_service>(
                    std::make_shared<cnetboot::tenant::webhook_resource_store>(),
                    std::make_shared<cnetboot::tenant::webhook_dispatcher>(
                        cnetboot::tenant::webhook_transport{}),
                    nullptr)});
        tenant::bind_workspace(
            {api,
                std::make_shared<cnetboot::tenant::workspace_service>(
                    std::make_shared<saas::workspace_directory>())});
        tenant::bind_job(
            {api,
                std::make_shared<cnetboot::tenant::job_service>(
                    std::make_shared<saas::async_job_runner>())});
    }
    billing::bind_billing(
        {{router, openapi, capsules}, std::make_shared<billing::billing_service>(engine)});

    auto has_perm = [&](cnetmod::http::http_method method,
                        std::string_view pattern,
                        std::string_view expected_perm) -> bool {
        for (const auto& ep : router.endpoints())
        {
            if (ep->method != method || ep->pattern != pattern)
                continue;
            const auto* perms = ep->metadata.find<cnetmod::http::required_permissions>();
            return perms != nullptr && std::ranges::contains(perms->all_of, std::string{expected_perm});
        }
        return false;
    };

    expect.check(
        has_perm(cnetmod::http::http_method::POST, "/api/v1/saas/api-keys", "saas:apikey:create") &&
            has_perm(
                cnetmod::http::http_method::DELETE_,
                "/api/v1/saas/api-keys/:id",
                "saas:apikey:delete") &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/saas/webhooks", "saas:webhook:create") &&
            has_perm(
                cnetmod::http::http_method::POST,
                "/api/v1/saas/workspaces/invites",
                "saas:workspace:invite") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/saas/jobs/:id", "saas:job:read") &&
            has_perm(
                cnetmod::http::http_method::POST,
                "/api/v1/billing/checkout",
                "billing:checkout:create") &&
            has_perm(
                cnetmod::http::http_method::POST,
                "/api/v1/billing/refunds",
                "billing:refund:create") &&
            has_perm(
                cnetmod::http::http_method::GET,
                "/api/v1/billing/invoices/:id",
                "billing:invoice:read"),
        "every tenant and billing control-plane route enforces RBAC required_permissions");
}

using test_models::demo_create_req;
using test_models::demo_create_resp;

void check_schema_reflection_and_crypto(checklist& expect)
{
    namespace crypto = cnetboot::framework::crypto;

    // 1. Unified BoringSSL crypto primitives
    expect.check(
        crypto::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "crypto::sha256_hex matches NIST test vector");
    expect.check(
        crypto::hmac_sha256_hex("key", "The quick brown fox jumps over the lazy dog") ==
            "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        "crypto::hmac_sha256_hex matches RFC 2104 test vector");

    const std::vector<std::uint8_t> raw{'c', 'n', 'e', 't', 'B', 'o', 'o', 't'};
    const auto b64 = crypto::base64_encode(raw);
    const auto decoded = crypto::base64_decode(b64);
    expect.check(
        b64 == "Y25ldEJvb3Q=" && decoded && *decoded == raw,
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
        [](cnetmod::http::request_context&,
            const demo_create_req& req) -> cnetmod::task<web::typed_api_result<demo_create_resp>> {
            co_return demo_create_resp{.id = 1, .active = true, .name = req.name};
        });

    auto str_of = [](const cnetmod::json::document& node) -> std::string {
        return cnetmod::json::from_document<std::string>(node).value_or("");
    };

    const auto doc = openapi->build_document();
    const auto& post_op = doc["paths"]["/api/v1/demo/items"]["post"];
    const auto& req_schema = post_op["requestBody"]["content"]["application/json"]["schema"];
    const auto& resp_schema = post_op["responses"]["200"]["content"]["application/json"]["schema"];

    expect.check(
        str_of(req_schema["type"]) == "object" &&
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
        if (s == "name")
            has_name = true;
        if (s == "quota")
            has_quota = true;
        if (s == "tags")
            has_tags = true;
        if (s == "note")
            has_note = true;
    }
    expect.check(
        has_name && has_quota && has_tags && !has_note,
        "schema_reflect marks only non-optional fields as required");

    expect.check(
        str_of(resp_schema["type"]) == "object" &&
            str_of(resp_schema["properties"]["id"]["type"]) == "integer" &&
            str_of(resp_schema["properties"]["active"]["type"]) == "boolean" &&
            str_of(resp_schema["properties"]["name"]["type"]) == "string",
        "api_router reflects 200 response JSON Schema from coroutine typed_api_result<T>");
}

using test_models::demo_flag_record;

struct demo_flag_spec
{
    using entity = demo_flag_record;
    static constexpr std::string_view base_path = "/api/v1/demo/flags";
    static constexpr std::string_view tag = "demo_flag";
    static constexpr std::string_view perm_prefix = "demo:flag";
    static constexpr auto id_field = &entity::id;
    static constexpr auto tenant_field = &entity::tenant_id;
    static constexpr auto readable =
        web::fields<&entity::id, &entity::key, &entity::enabled, &entity::note>;
    static constexpr auto writable = web::fields<&entity::key, &entity::enabled, &entity::note>;
    static constexpr auto filterable = web::fields<&entity::key, &entity::enabled>;
};

struct archived_flag_spec : demo_flag_spec
{
    static constexpr std::string_view base_path = "/api/v1/demo/archived";
    static constexpr std::string_view resource_name = "archived_flag";
};

using test_models::demo_approve_req;
using test_models::demo_approve_resp;
using test_models::demo_stats_resp;
using test_models::validated_signup_req;

class in_memory_flag_store
{
public:
    using resource_spec = demo_flag_spec;
    auto list(std::string_view tenant_id, const cnetboot::framework::pagination::resource_query& q)
        -> cnetmod::task<
            std::expected<cnetboot::framework::pagination::page_result<demo_flag_record>, error_code>>
    {
        cnetboot::framework::pagination::page_result<demo_flag_record> page{
            .page = q.page.page,
            .page_size = q.page.page_size,
        };
        for (const auto& [_, row] : rows_)
        {
            if (row.tenant_id == tenant_id)
                page.items.push_back(row);
        }
        page.total = static_cast<std::int64_t>(page.items.size());
        co_return page;
    }

    auto find(std::string_view tenant_id, const std::uint64_t& id)
        -> cnetmod::task<std::expected<std::optional<demo_flag_record>, error_code>>
    {
        const auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant_id)
            co_return std::optional<demo_flag_record>{std::nullopt};
        co_return std::optional<demo_flag_record>{it->second};
    }

    auto save(demo_flag_record entity, bool is_create)
        -> cnetmod::task<std::expected<demo_flag_record, error_code>>
    {
        if (is_create)
            entity.id = ++seq_;
        rows_[entity.id] = entity;
        co_return entity;
    }

    auto remove(std::string_view tenant_id, const std::uint64_t& id)
        -> cnetmod::task<std::expected<bool, error_code>>
    {
        const auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant_id)
            co_return false;
        rows_.erase(it);
        co_return true;
    }

private:
    std::uint64_t seq_{0};
    std::map<std::uint64_t, demo_flag_record> rows_;
};

void check_composable_resource_engine(checklist& expect)
{
    cnetmod::http::router routes;
    auto openapi = std::make_shared<web::openapi_builder>();
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    auto store = std::make_shared<in_memory_flag_store>();
    web::api_router api{routes, openapi, capsules};

    cnetmod::http::router shared;
    auto schema = std::make_shared<web::openapi_builder>();
    web::api_router shared_api{shared, schema, capsules};
    web::service_api{shared_api, store}.crud<demo_flag_spec>();
    web::service_api{shared_api, store}.crud<archived_flag_spec>();
    expect.check(
        schema->operations().size() == 10 &&
            std::ranges::any_of(
                schema->operations(),
                [](const auto& op) { return op.operation_id == "archived_flag_list"; }),
        "resources sharing one tag retain distinct operation IDs");

    cnetmod::http::router offline;
    web::service_api<in_memory_flag_store>::offline(offline).crud();
    cnetmod::http::router live;
    web::service_api{web::api_router{live, {}, capsules}, store}.crud();
    expect.check(
        !live.endpoints().empty() && offline.endpoints().size() == live.endpoints().size() &&
            web::wire::export_proto(offline) == web::wire::export_proto(live),
        "service_api infers the policy and exports identical live and offline contracts");

    web::service_api{api, store}.crud<demo_flag_spec>([](auto& resource) {
        resource
            .override_list(
                [](const saas::tenant_scope&,
                    cnetmod::http::request_context&) -> cnetmod::task<web::api_result> {
                    co_return cnetmod::json::object({{"items", cnetmod::json::array()}, {"total", 0}});
                })
            .template member_action<demo_approve_req>(
                "POST",
                "/:id/approve",
                "approve",
                [](const saas::tenant_scope&,
                    const demo_flag_record& entity,
                    const demo_approve_req&) -> cnetmod::task<web::typed_api_result<demo_approve_resp>> {
                    co_return demo_approve_resp{.id = entity.id, .approved = true};
                },
                "Approve feature flag rollout")
            .collection_action(
                "GET",
                "/stats",
                "read",
                [](const saas::tenant_scope&, cnetmod::http::request_context&)
                    -> cnetmod::task<web::typed_api_result<demo_stats_resp>> {
                    co_return demo_stats_resp{.total_flags = 5, .enabled_flags = 3};
                },
                "Aggregate feature flag statistics");
    });

    auto has_perm = [&](cnetmod::http::http_method method,
                        std::string_view pattern,
                        std::string_view expected_perm) -> bool {
        for (const auto& ep : routes.endpoints())
        {
            if (ep->method != method || ep->pattern != pattern)
                continue;
            const auto* perms = ep->metadata.find<cnetmod::http::required_permissions>();
            return perms != nullptr && std::ranges::contains(perms->all_of, std::string{expected_perm});
        }
        return false;
    };

    {
        web::openapi_builder isolated;
        isolated.add_operation({.method = "GET", .path = "/first", .operation_id = "shared"});
        bool rejected = false;
        try
        {
            isolated.add_operation({.method = "GET", .path = "/second", .operation_id = "shared"});
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        expect.check(rejected, "duplicate operation IDs fail before SDK generation");
    }
    const auto rpc = web::wire::enabled();
    const auto count = 7u *
        (1u + rpc + !web::wire::stream_name("/cnetboot.v1.DemoFlagService/DemoFlagRead").empty());
    expect.check(
        routes.endpoints().size() == count &&
            (!rpc ||
                (has_perm(
                     cnetmod::http::http_method::POST,
                     "/cnetboot.v1.DemoFlagService/DemoFlagRead",
                     "demo:flag:read") &&
                    has_perm(
                        cnetmod::http::http_method::POST,
                        "/cnetboot.v1.DemoFlagService/DemoFlagCollectionStats",
                        "demo:flag:read"))) &&
            has_perm(cnetmod::http::http_method::POST, "/api/v1/demo/flags", "demo:flag:create") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/demo/flags", "demo:flag:list") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/demo/flags/:id", "demo:flag:read") &&
            has_perm(cnetmod::http::http_method::PATCH, "/api/v1/demo/flags/:id", "demo:flag:update") &&
            has_perm(cnetmod::http::http_method::DELETE_, "/api/v1/demo/flags/:id", "demo:flag:delete") &&
            has_perm(
                cnetmod::http::http_method::POST,
                "/api/v1/demo/flags/:id/approve",
                "demo:flag:approve") &&
            has_perm(cnetmod::http::http_method::GET, "/api/v1/demo/flags/stats", "demo:flag:read"),
        "resource_builder mounts 5 CRUD + member_action + collection_action with derived RBAC");

    if (rpc)
    {
        cnetmod::http::router partial;
        web::api_router partial_api{partial, {}, capsules};
        web::service_api{partial_api, store}.crud<demo_flag_spec>([](auto& builder) {
            builder.only(web::crud_op::create | web::crud_op::read)
                .without(web::crud_op::read)
                .override_create(
                    [](const saas::tenant_scope&,
                        cnetmod::http::request_context&,
                        const cnetmod::json::document& body) -> cnetmod::task<web::api_result> {
                        co_return cnetmod::json::object({{"key", body["key"]}});
                    });
        });
        const auto contract = web::wire::export_proto(partial);
        expect.check(
            contract.contains("rpc DemoFlagCreate(") && !contract.contains("rpc DemoFlagRead(") &&
                !contract.contains("rpc DemoFlagList("),
            "resource pruning also removes RPC bindings");
    }

    // Verify OpenAPI 3.1 field-level firewall schemas
    const auto doc = openapi->build_document();
    const auto& post_req = doc["paths"]["/api/v1/demo/flags"]["post"]["requestBody"]["content"]
                              ["application/json"]["schema"]["properties"];
    const auto& get_resp = doc["paths"]["/api/v1/demo/flags/{id}"]["get"]["responses"]["200"]["content"]
                              ["application/json"]["schema"]["properties"];
    const auto& approve_req = doc["paths"]["/api/v1/demo/flags/{id}/approve"]["post"]["requestBody"]
                                 ["content"]["application/json"]["schema"]["properties"];
    const auto& stats_resp = doc["paths"]["/api/v1/demo/flags/stats"]["get"]["responses"]["200"]["content"]
                                ["application/json"]["schema"]["properties"];

    expect.check(
        post_req.contains("key") && post_req.contains("enabled") && !post_req.contains("id") &&
            !post_req.contains("tenant_id") && !post_req.contains("secret_hash"),
        "POST requestBody schema enforces writable whitelist (blocks id/tenant_id/secret_hash)");

    expect.check(
        get_resp.contains("id") && get_resp.contains("key") && get_resp.contains("enabled") &&
            !get_resp.contains("secret_hash"),
        "GET response schema enforces readable whitelist (never leaks secret_hash)");

    expect.check(
        approve_req.contains("reason") && stats_resp.contains("total_flags"),
        "member_action and collection_action reflect typed OpenAPI 3.1 schemas");

    // Verify runtime field-level mass-assignment protection & read projection
    demo_flag_record row{.id = 42, .tenant_id = "tenant-a", .secret_hash = "top_secret"};
    const auto malicious_payload = cnetmod::json::object({
        {"id", 999},
        {"tenant_id", "tenant-evil"},
        {"secret_hash", "hacked"},
        {"key", "dark_mode"},
        {"enabled", true},
    });
    const bool applied = web::detail::apply_writable_fields(
        row,
        malicious_payload,
        demo_flag_spec::writable);
    const auto projected = web::detail::project_fields(row, demo_flag_spec::readable);
    expect.check(
        applied && row.id == 42 && row.tenant_id == "tenant-a" && row.secret_hash == "top_secret" &&
            row.key == "dark_mode" && row.enabled && projected.contains("key") &&
            !projected.contains("secret_hash"),
        "runtime field firewall blocks mass assignment and redacts non-readable fields");

    // Verify route-driven RBAC permission catalog extraction & boot-time security audit
    const auto catalog = cnetboot::security::extract_permission_catalog(routes);
    const auto audit = cnetboot::security::verify_route_security(routes);
    const auto seed_sql = cnetboot::security::render_permission_seed_sql(catalog);
    expect.check(
        audit.ok() && audit.total_routes == count && audit.rbac_routes == count && catalog.size() == 6 &&
            seed_sql.contains("INSERT IGNORE INTO sys_menu") && seed_sql.contains("demo:flag:approve") &&
            seed_sql.contains("demo:flag:create"),
        "permission_sync extracts full RBAC catalog and generates idempotent seed SQL");

    // Verify zero-dependency TypeScript SDK emission & interactive /docs renderer
    const auto ts_sdk = web::emit_typescript_sdk(*openapi);
    const auto docs_html = web::render_docs_html("cnetBoot SaaS API", "/openapi.json");
    expect.check(
        ts_sdk.contains("export class CnetBootClient") &&
            ts_sdk.contains("export type DemoFlagMemberApproveRequest") &&
            ts_sdk.contains("reason: string;") && ts_sdk.contains("force?: boolean;") &&
            ts_sdk.contains("export type DemoFlagCollectionStatsResponse") &&
            ts_sdk.contains("/api/v1/demo/flags/${encodeURIComponent(String(id))}/approve") &&
            ts_sdk.contains("page?: number;") && docs_html.contains("/openapi.json"),
        "ts_sdk_emitter generates strongly-typed TypeScript client and /docs HTML");
}

void check_in_process_e2e_pipeline(checklist& expect)
{
    cnetmod::http::router routes;
    auto openapi = std::make_shared<web::openapi_builder>();
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({.tenant_id = "tenant-a", .plan = "pro"});
    capsules->put({.tenant_id = "tenant-b", .plan = "pro"});

    auto store = std::make_shared<in_memory_flag_store>();
    cnetmod::metrics_collector metrics;
    web::api_router api{routes, openapi, capsules};

    routes.get("/metrics", cnetmod::metrics_handler(metrics));

    api.post_json<validated_signup_req>(
        {.path = "/api/v1/demo/signup",
            .summary = "Validated signup",
            .operation_id = "demoSignup",
            .tag = "demo",
            .is_anonymous = true},
        [](cnetmod::http::request_context&,
            const validated_signup_req& req) -> cnetmod::task<web::api_result> {
            co_return cnetmod::json::object({{"email", req.email}, {"seats", req.seats}});
        });

    web::service_api{api, store}.crud<demo_flag_spec>([](auto& resource) {
        resource.page_bounds({.max_size = 50, .max_page = 200, .max_offset = 10'000})
            .strict_pagination(true)
            .template member_action<demo_approve_req>(
                "POST",
                "/:id/approve",
                "approve",
                [](const saas::tenant_scope&,
                    const demo_flag_record& entity,
                    const demo_approve_req&) -> cnetmod::task<web::typed_api_result<demo_approve_resp>> {
                    co_return demo_approve_resp{.id = entity.id, .approved = true};
                });
    });

    cnetboot::framework::tenant::tenant_options tenant_opts{
        .enabled = true,
        .require_header = false,
        .header_name = "X-Tenant-Id",
        .default_tenant = "tenant-a",
    };

    std::vector<cnetmod::http::middleware_fn> chain;
    chain.push_back(cnetmod::recover());
    chain.push_back(cnetmod::request_id());
    if (auto trace_mw = cnetmod::http::tracing::tracing_middleware({
            .emit_response_traceparent = true,
            .on_end = [](const cnetmod::http::tracing::completed_span&) {},
        }))
    {
        chain.push_back(std::move(trace_mw));
    }
    chain.push_back(cnetmod::metrics_middleware(metrics));
    chain.push_back(
        cnetmod::cors({
            .allow_origins = {"https://app.cnetboot.dev"},
            .allow_headers = {"Content-Type", "X-Tenant-Id"},
        }));
    chain.push_back(cnetboot::framework::tenant::tenant_middleware(tenant_opts));
    chain.push_back(web::trace_debug_middleware(false));

    web::test_client client{routes, std::move(chain)};

    // 1. CORS preflight + X-Request-ID + W3C traceparent propagation through native cnetmod middleware
    const auto preflight = client.options(
        "/api/v1/demo/flags",
        {{"Origin", "https://app.cnetboot.dev"}, {"Access-Control-Request-Method", "POST"}});
    expect.check(
        preflight.status == 204 && !preflight.header("X-Request-ID").empty() &&
            preflight.header("traceparent").starts_with("00-") &&
            preflight.header("Access-Control-Allow-Origin") == "https://app.cnetboot.dev",
        "in-process test_client executes native cnetmod CORS + X-Request-ID + W3C traceparent");

    const auto sample_line = web::format_trace_line(
        {.trace_id = "0123456789abcdef0123456789abcdef",
            .span_id = "0123456789abcdef",
            .request_id = "req-42",
            .tenant_id = "tenant-a",
            .user_id = 7,
            .method = "POST",
            .path = "/api/v1/demo/flags"},
        200,
        1234);
    expect.check(
        sample_line.contains("[TRACE]") &&
            sample_line.contains("trace_id=0123456789abcdef0123456789abcdef") &&
            sample_line.contains("req_id=req-42") && sample_line.contains("tenant=tenant-a") &&
            sample_line.contains("user=7") && sample_line.contains("elapsed_us=1234"),
        "trace_debug formats correlated canonical trace line");

    // Verify sequential request timeline ([REQ#0001][0] >>> -> [1] SQL -> [2] <<<) & redaction
    {
        web::request_debug_journal j{1, true, 512};
        j.enable_capture(true);
        const auto s0 = j.format_step(
            ">>>",
            "POST /api/auth/login | body=" +
                web::sanitize_debug_payload(R"({"username":"alice","password":"super_secret_123"})"));
        const auto s1 = j.format_step("SQL", "SELECT * FROM sys_user WHERE user_name = 'alice'", 320);
        const auto s2 = j.format_step(
            "<<<",
            "200 | body=" +
                web::sanitize_debug_payload(R"({"accessToken":"jwt_secret_xyz","expiresIn":3600})"),
            980);
        expect.check(
            s0.starts_with("[REQ#0001][0] >>> ") && !s0.contains("super_secret_123") &&
                s0.contains("\"password\":\"***\"") &&
                s1.starts_with("[REQ#0001][1] SQL (320 us) SELECT") &&
                s2.starts_with("[REQ#0001][2] <<< (980 us) 200") && !s2.contains("jwt_secret_xyz") &&
                s2.contains("\"accessToken\":\"***\"") && j.captured_lines().size() == 3,
            "request_debug_journal numbers request -> SQL -> response sequentially and redacts secrets");
    }

    // 2. Compile-time validate(dto, v) + RFC 9457 Problem Details
    const auto bad_signup = client.post_json(
        "/api/v1/demo/signup",
        cnetmod::json::object({{"email", "not-an-email"}, {"seats", 0}}));
    const auto bad_json = bad_signup.json();
    expect.check(
        bad_signup.status == 400 &&
            bad_signup.header("Content-Type").contains("application/problem+json") && bad_json &&
            bad_json->contains("errors") && (*bad_json)["errors"].get_array().size() == 2,
        "api_router auto-runs validate(dto, v) and responds with RFC 9457 Problem Details");

    // 3. End-to-end resource_engine CRUD + tenant RLS cross-tenant 404 + member_action
    const auto created = client.post_json(
        "/api/v1/demo/flags",
        cnetmod::json::object({
            {"key", "ai_fast_mode"},
            {"enabled", true},
            {"tenant_id", "tenant-evil"},
            {"secret_hash", "leaked"},
        }),
        {{"X-Tenant-Id", "tenant-a"}});
    const auto created_json = created.json();
    expect.check(
        created.status == 200 && created_json && created_json->contains("id") &&
            !created_json->contains("secret_hash"),
        "resource_engine POST creates entity under tenant-a and redacts non-readable fields");

    const auto cross_tenant = client.get("/api/v1/demo/flags/1", {{"X-Tenant-Id", "tenant-b"}});
    expect.check(
        cross_tenant.status == 404,
        "resource_engine enforces tenant RLS: tenant-b receives 404 for tenant-a entity");

    const auto approved = client.post_json(
        "/api/v1/demo/flags/1/approve",
        cnetmod::json::object({{"reason", "canary passed"}}),
        {{"X-Tenant-Id", "tenant-a"}});
    const auto approved_json = approved.json();
    expect.check(
        approved.status == 200 && approved_json &&
            cnetmod::json::from_document<bool>((*approved_json)["approved"]).value_or(false),
        "resource_engine member_action executes with RLS entity preloading");

    if (web::wire::enabled())
    {
        namespace wire = web::wire;
        const auto proto = wire::export_proto(routes);
        expect.check(
            proto.contains("rpc DemoFlagCreate(DemoFlagMutation) returns (DemoFlagResource)") &&
                proto.contains("rpc DemoFlagList(DemoFlagListRequest) returns (DemoFlagResourcePage)") &&
                proto.contains("optional bool enabled") && !proto.contains("secret_hash") &&
                !proto.contains("tenant_id"),
            "resource contracts expose only projected fields and preserve PATCH presence");
        auto call = [&](std::string operation,
                        std::string payload,
                        std::string tenant = "tenant-a",
                        std::string media = "application/grpc") {
            std::string frame(5, char{});
            frame[4] = static_cast<char>(payload.size());
            return client.request(
                "POST",
                "/cnetboot.v1.DemoFlagService/DemoFlag" + operation,
                frame + payload,
                {{"Content-Type", media}, {"X-Tenant-Id", tenant}},
                true);
        };
        using mutation = web::detail::resource_message<demo_flag_spec, true>;
        using row = web::detail::resource_message<demo_flag_spec, false>;
        const auto made = call(
            "Create",
            mutation::serialize(cnetmod::json::object({{"key", "rpc_flag"}, {"enabled", true}})));
        auto read_row = [](const auto& reply) {
            return reply.body.size() > 5 ? row::parse(reply.body.substr(5)) : std::nullopt;
        };
        const auto saved = read_row(made);
        expect.check(
            saved && (*saved)["key"].get<std::string>() == "rpc_flag" && (*saved)["enabled"].get<bool>(),
            "binary gRPC create returns a projected entity");
        const auto id = wire::encode({{1, std::string{"2"}}});
        const auto read = read_row(call("Read", id));
        const auto other = call("Read", id, "tenant-b");
        expect.check(
            read && (*read)["id"].get<std::uint64_t>() == 2 && !read_row(other),
            "RPC path arguments use the same tenant-scoped lookup");
        const auto patch = mutation::serialize(cnetmod::json::object({{"enabled", false}})) +
            wire::encode({{4, std::string{"2"}}});
        const auto updated = read_row(call("Update", patch));
        expect.check(
            updated && !(*updated)["enabled"].get<bool>() &&
                (*updated)["key"].get<std::string>() == "rpc_flag",
            "binary PATCH preserves omitted fields");
        auto page =
            call("List", R"({"page":2,"pageSize":7,"enabled":false})", "tenant-a", "application/grpc+json");
        expect.check(
            page.body.contains(R"("pageSize":7)") && page.body.contains(R"("page":2)") &&
                !page.body.contains("secret_hash"),
            "gRPC JSON list applies pagination and projection");
        auto invalid_page = call("List", R"({"page":201})", "tenant-a", "application/grpc+json");
        expect.check(
            !invalid_page.body.contains("rpc_flag") &&
                client.get("/api/v1/demo/flags?page=201").status == 400,
            "strict pagination rejects out-of-range requests over both transports");
        auto binary = call("List", {});
        expect.check(
            binary.body.size() > 5 && binary.body.contains("rpc_flag"),
            "binary page contains projected rows");
        auto approved_rpc =
            call("MemberApprove", R"({"id":"2","reason":"ok"})", "tenant-a", "application/grpc+json");
        expect.check(
            approved_rpc.body.contains(R"("approved":true)"),
            "member action resolves RPC path and DTO");
        auto deleted = call("Delete", id);
        expect.check(
            deleted.body.size() == 5 && client.get("/api/v1/demo/flags/2").status == 404,
            "gRPC delete is visible over HTTP");
    }

    // 4. Native cnetmod Prometheus /metrics endpoint
    const auto metrics_resp = client.get("/metrics");
    expect.check(
        metrics_resp.status == 200 && metrics_resp.body.contains("http_requests_total") &&
            metrics.requests_total.load() >= 4,
        "native cnetmod metrics_middleware & /metrics handler record live requests");

    // 5. Anti-duplicate submission (automatic fingerprint 409) & explicit Idempotency-Key replay
    {
        cnetmod::http::router idem_routes;
        web::api_router idem_api{idem_routes};
        int repeat_hits = 0;
        int idem_hits = 0;

        idem_api.post_json(
            {.path = "/api/v1/demo/submit", .is_anonymous = true, .repeat_submit_seconds = 10},
            [&repeat_hits](cnetmod::http::request_context&) -> cnetmod::task<web::api_result> {
                ++repeat_hits;
                co_return cnetmod::json::object({{"count", repeat_hits}});
            });

        idem_api.post_json(
            {.path = "/api/v1/demo/pay",
                .is_anonymous = true,
                .idempotency_ttl_seconds = 60,
                .require_idempotency_key = true},
            [&idem_hits](cnetmod::http::request_context&) -> cnetmod::task<web::api_result> {
                ++idem_hits;
                co_return cnetmod::json::object({{"chargeSeq", idem_hits}});
            });

        auto idem_store = std::make_shared<web::in_memory_idempotency_store>();
        std::vector<cnetmod::http::middleware_fn> idem_chain;
        idem_chain.push_back(cnetboot::framework::tenant::tenant_middleware(tenant_opts));
        idem_chain.push_back(web::idempotency_middleware(idem_store));
        web::test_client idem_client{idem_routes, std::move(idem_chain)};

        const auto payload_a = cnetmod::json::object({{"item", "gpu-cluster"}, {"qty", 1}});
        const auto payload_b = cnetmod::json::object({{"item", "gpu-cluster"}, {"qty", 2}});

        // Repeat submit without Idempotency-Key: same anonymous client blocked with 409,
        // distinct anonymous client (different User-Agent) is isolated and allowed,
        // and distinct payload from same client passes.
        const auto sub1 = idem_client.post_json(
            "/api/v1/demo/submit",
            payload_a,
            {{"User-Agent", "BrowserA"}});
        const auto sub2 = idem_client.post_json(
            "/api/v1/demo/submit",
            payload_a,
            {{"User-Agent", "BrowserA"}});
        const auto sub_other_anon = idem_client.post_json(
            "/api/v1/demo/submit",
            payload_a,
            {{"User-Agent", "BrowserB"}});
        const auto sub3 = idem_client.post_json(
            "/api/v1/demo/submit",
            payload_b,
            {{"User-Agent", "BrowserA"}});
        expect.check(
            sub1.status == 200 && sub2.status == 409 && sub_other_anon.status == 200 &&
                sub3.status == 200 && repeat_hits == 3,
            "repeat_submit_seconds blocks anonymous double-click with 409 without blocking other anonymous "
            "clients");

        // Explicit Idempotency-Key: missing key -> 400, first call -> 200, second call -> replayed 200
        const auto pay_no_key = idem_client.post_json("/api/v1/demo/pay", payload_a);
        const auto pay1 = idem_client.post_json(
            "/api/v1/demo/pay",
            payload_a,
            {{"Idempotency-Key", "pay-key-001"}});
        const auto pay2 = idem_client.post_json(
            "/api/v1/demo/pay",
            payload_a,
            {{"Idempotency-Key", "pay-key-001"}});
        expect.check(
            pay_no_key.status == 400 && pay1.status == 200 &&
                pay1.header("X-Idempotent-Replayed") == "false" && pay2.status == 200 &&
                pay2.header("X-Idempotent-Replayed") == "true" && pay1.body == pay2.body && idem_hits == 1,
            "require_idempotency_key enforces header and replays cached response without re-executing "
            "handler");
    }
}

struct pyramid_order_spec
{
    using entity = test_models::pyramid_order_record;
    static constexpr std::string_view base_path = "/api/v1/demo/orders";
    static constexpr std::string_view tag = "pyramid_order";
    static constexpr std::string_view perm_prefix = "demo:order";
    static constexpr auto id_field = &entity::id;
    static constexpr auto tenant_field = &entity::tenant_id;
    static constexpr auto dept_field = &entity::dept_id;
    static constexpr auto owner_field = &entity::owner_id;
    static constexpr auto readable =
        web::fields<&entity::id, &entity::tenant_id, &entity::dept_id, &entity::owner_id, &entity::status>;
    static constexpr auto writable = web::fields<&entity::status>;
    static constexpr auto filterable = web::fields<&entity::status>;
};

class in_memory_order_store
{
public:
    void seed(test_models::pyramid_order_record row)
    {
        rows_[row.id] = std::move(row);
    }

    auto list(std::string_view, const cnetboot::framework::pagination::resource_query& q)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<test_models::pyramid_order_record>,
            error_code>>
    {
        cnetboot::framework::pagination::page_result<test_models::pyramid_order_record> page{
            .page = q.page.page,
            .page_size = q.page.page_size
        };
        for (const auto& [_, r] : rows_)
            page.items.push_back(r);
        page.total = static_cast<std::int64_t>(page.items.size());
        co_return page;
    }

    auto find(std::string_view, const std::uint64_t& id)
        -> cnetmod::task<std::expected<std::optional<test_models::pyramid_order_record>, error_code>>
    {
        const auto it = rows_.find(id);
        if (it == rows_.end())
            co_return std::optional<test_models::pyramid_order_record>{std::nullopt};
        co_return std::optional<test_models::pyramid_order_record>{it->second};
    }

    auto save(test_models::pyramid_order_record row, bool is_create)
        -> cnetmod::task<std::expected<test_models::pyramid_order_record, error_code>>
    {
        if (is_create && row.id == 0)
            row.id = static_cast<std::uint64_t>(rows_.size() + 1);
        rows_[row.id] = row;
        co_return row;
    }

    auto remove(std::string_view, const std::uint64_t& id) -> cnetmod::task<std::expected<bool, error_code>>
    {
        co_return rows_.erase(id) > 0;
    }

private:
    std::map<std::uint64_t, test_models::pyramid_order_record> rows_;
};

void check_dual_axis_pyramid_rls(checklist& expect)
{
    saas::hierarchy_directory dir;
    // Tenant Pyramid: HQ(1) -> East(2) -> Shanghai(3); isolated Other(99)
    dir.upsert_tenant({.id = 1, .key = "hq", .parent_id = 0});
    dir.upsert_tenant({.id = 2, .key = "east", .parent_id = 1});
    dir.upsert_tenant({.id = 3, .key = "shanghai", .parent_id = 2});
    dir.upsert_tenant({.id = 99, .key = "other", .parent_id = 0});
    // Dept Pyramid under East(2): SalesRoot(10) -> TeamA(11), TeamB(12)
    dir.upsert_department({.id = 10, .tenant_id = 2, .parent_id = 0});
    dir.upsert_department({.id = 11, .tenant_id = 2, .parent_id = 10});
    dir.upsert_department({.id = 12, .tenant_id = 2, .parent_id = 10});

    // 1. HQ auditor: reads HQ + subsidiaries {1,2,3}, writes only HQ {1}
    const auto hq_scope = dir.resolve({
        .user_id = 100,
        .tenant_id = 1,
        .data_scope = saas::hierarchy_data_scope::all,
        .can_read_child_tenants = true,
        .can_write_child_tenants = false,
    });
    expect.check(
        hq_scope.has_value() && hq_scope->readable_tenant_ids().size() == 3 &&
            hq_scope->writable_tenant_ids().size() == 1 && hq_scope->can_read(2, 11, 501) &&
            !hq_scope->can_write(2, 11, 501) && !hq_scope->can_read(99, 1, 1),
        "HQ hierarchy_scope reads subsidiary pyramid but denies cross-tenant writes");

    // 2. Real cnetmod ORM/XML dual-axis SQL interception for HQ SELECT / UPDATE / INSERT
    const auto hq_select = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
        cnetmod::orm::sql_operation::query,
        {.sql = "SELECT * FROM pyramid_order WHERE status = ?",
            .parameters = {cnetmod::orm::param_value::from_string("open")}},
        *hq_scope);
    expect.check(
        hq_select.has_value() && hq_select->sql.contains("tenant_id") &&
            hq_select->parameters.size() == 4, // 1 original + 3 readable tenants
        "cnetmod multi_tenant interceptor injects readable tenant pyramid into SELECT");

    const auto hq_forged_insert = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
        cnetmod::orm::sql_operation::insert,
        {.sql = "INSERT INTO pyramid_order (tenant_id, dept_id, owner_id, status) VALUES (?, ?, ?, ?)",
            .parameters =
                {cnetmod::orm::param_value::from_int(2),
                    cnetmod::orm::param_value::from_int(11),
                    cnetmod::orm::param_value::from_int(501),
                    cnetmod::orm::param_value::from_string("open")}},
        *hq_scope);
    expect.check(
        !hq_forged_insert.has_value(),
        "cnetmod fail-closed interceptor rejects INSERT targeting non-writable child tenant");

    // 3. Branch director (dept_and_children, read {10,11,12}, write only {10})
    const auto director_scope = dir.resolve({
        .user_id = 200,
        .tenant_id = 2,
        .dept_id = 10,
        .data_scope = saas::hierarchy_data_scope::dept_and_children,
        .can_write_child_depts = false,
    });
    const auto dir_select = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
        cnetmod::orm::sql_operation::query,
        {.sql = "SELECT * FROM pyramid_order WHERE status = ?",
            .parameters = {cnetmod::orm::param_value::from_string("open")}},
        *director_scope);
    expect.check(
        director_scope.has_value() && dir_select.has_value() && dir_select->sql.contains("tenant_id") &&
            dir_select->sql.contains("dept_id") &&
            dir_select->parameters.size() == 5, // status + tenant(2) + depts(10,11,12)
        "dual-axis interceptor injects BOTH tenant_id AND dept_id pyramid into SELECT");

    // 4. Regular employee (self_only, user=501)
    const auto emp_scope = dir.resolve({
        .user_id = 501,
        .tenant_id = 2,
        .dept_id = 11,
        .data_scope = saas::hierarchy_data_scope::self_only,
    });
    const auto emp_select = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
        cnetmod::orm::sql_operation::query,
        {.sql = "SELECT * FROM pyramid_order WHERE status = ?",
            .parameters = {cnetmod::orm::param_value::from_string("open")}},
        *emp_scope);
    expect.check(
        emp_scope.has_value() && emp_select.has_value() && emp_select->sql.contains("tenant_id") &&
            emp_select->sql.contains("owner_id") &&
            emp_select->parameters.size() == 3, // status + tenant(2) + owner(501)
        "dual-axis interceptor injects tenant_id AND owner_id for self_only scope");

    // 5. In-process HTTP test_client + resource_engine dual-axis read/write separation
    cnetmod::http::router routes;
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({.tenant_id = "hq", .plan = "enterprise"});
    capsules->put({.tenant_id = "east", .plan = "enterprise"});
    capsules->put({.tenant_id = "other", .plan = "pro"});

    auto order_store = std::make_shared<in_memory_order_store>();
    order_store->seed({.id = 1, .tenant_id = 2, .dept_id = 11, .owner_id = 501, .status = "open"});

    web::api_router api{routes, {}, capsules};
    web::service_api{api, order_store}.crud<pyramid_order_spec>();

    const auto other_scope = dir.resolve(
        {.user_id = 900, .tenant_id = 99, .data_scope = saas::hierarchy_data_scope::all});
    const auto peer_scope = dir.resolve(
        {.user_id = 502,
            .tenant_id = 2,
            .dept_id = 11,
            .data_scope = saas::hierarchy_data_scope::self_only});

    auto bind_scope_mw = [&](saas::hierarchy_scope active) -> cnetmod::http::middleware_fn {
        return [active = std::move(active)](
                   cnetmod::http::request_context& req,
                   cnetmod::http::next_fn next) -> cnetmod::task<void> {
            req.scope().bind(std::make_shared<saas::hierarchy_scope>(active));
            co_await next();
        };
    };

    cnetboot::framework::tenant::tenant_options topts{
        .enabled = true,
        .require_header = false,
        .header_name = "X-Tenant-Id",
        .default_tenant = "hq"
    };

    auto make_client = [&](const saas::hierarchy_scope& s) {
        std::vector<cnetmod::http::middleware_fn> mw;
        mw.push_back(cnetboot::framework::tenant::tenant_middleware(topts));
        mw.push_back(bind_scope_mw(s));
        return web::test_client{routes, std::move(mw)};
    };

    const auto hq_client = make_client(*hq_scope);
    const auto hq_get = hq_client.get("/api/v1/demo/orders/1", {{"X-Tenant-Id", "hq"}});
    const auto hq_patch = hq_client.patch_json(
        "/api/v1/demo/orders/1",
        cnetmod::json::object({{"status", "tampered"}}),
        {{"X-Tenant-Id", "hq"}});
    const auto other_get =
        make_client(*other_scope).get("/api/v1/demo/orders/1", {{"X-Tenant-Id", "other"}});
    const auto peer_get = make_client(*peer_scope).get("/api/v1/demo/orders/1", {{"X-Tenant-Id", "east"}});
    const auto dir_get =
        make_client(*director_scope).get("/api/v1/demo/orders/1", {{"X-Tenant-Id", "east"}});

    expect.check(
        hq_get.status == 200 && hq_patch.status == 403 && other_get.status == 404 &&
            peer_get.status == 404 && dir_get.status == 200,
        "resource_engine enforces dual-axis HTTP RLS: HQ read=200/write=403, other=404, peer=404, "
        "director=200");

    // 6. Complex SQL stress suite across BOTH MySQL (?) and PostgreSQL ($1..$N) dialects:
    //    JOINs with aliases, GROUP BY + HAVING + aggregates, window functions, UPDATE/DELETE, INSERT.
    {
        // 6a. Single-table interceptor fail-closed rejects multi-table JOINs without explicit join target;
        //     apply_join_dual_axis_rls handles MySQL LEFT JOIN + alias + COALESCE + ORDER BY + LIMIT safely!
        const cnetmod::orm::intercepted_statement mysql_join_stmt{
            .sql = "SELECT o.id, o.status, COALESCE(d.dept_name, '') AS dept_name "
                   "FROM pyramid_order o "
                   "LEFT JOIN sys_dept d ON d.dept_id = o.dept_id AND d.deleted = 0 "
                   "WHERE o.status = ? "
                   "ORDER BY o.id DESC LIMIT ? OFFSET ?",
            .parameters = {
                cnetmod::orm::param_value::from_string("open"),
                cnetmod::orm::param_value::from_int(20),
                cnetmod::orm::param_value::from_int(0)
            },
        };
        const auto single_table_reject = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::query,
            mysql_join_stmt,
            *director_scope,
            cnetmod::orm::sql_dialect::mysql);
        expect.check(
            !single_table_reject.has_value(),
            "single-table apply_dual_axis_rls fail-closed rejects implicit multi-table JOINs");

        const auto mysql_join = saas::apply_join_dual_axis_rls(
            mysql_join_stmt,
            *director_scope,
            {.primary_alias = "o", .left_joined_tenant_aliases = {"d"}},
            cnetmod::orm::sql_dialect::mysql);
        const bool join_order_ok = mysql_join.has_value() &&
            mysql_join->sql.find("o.tenant_id") < mysql_join->sql.find("ORDER BY") &&
            mysql_join->sql.find("d.tenant_id IS NULL OR d.tenant_id") < mysql_join->sql.find("ORDER BY") &&
            mysql_join->sql.find("o.dept_id") < mysql_join->sql.find("ORDER BY") &&
            mysql_join->sql.contains("LIMIT ? OFFSET ?") &&
            mysql_join->parameters.size() == 8; // 3 original + 1 o.tenant + 1 d.tenant + 3 depts
        expect.check(
            join_order_ok,
            "MySQL LEFT JOIN + alias + COALESCE + ORDER BY + LIMIT preserves LEFT JOIN and injects RLS "
            "before ORDER BY");

        // 6b. MySQL: GROUP BY + HAVING + COUNT/SUM/CASE aggregates
        const auto mysql_agg = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::query,
            {.sql = "SELECT o.dept_id, COUNT(*) AS cnt, "
                    "SUM(CASE WHEN o.status = ? THEN 1 ELSE 0 END) AS open_cnt "
                    "FROM pyramid_order o "
                    "WHERE o.deleted = 0 "
                    "GROUP BY o.dept_id "
                    "HAVING COUNT(*) > ? "
                    "ORDER BY cnt DESC",
                .parameters =
                    {cnetmod::orm::param_value::from_string("open"),
                        cnetmod::orm::param_value::from_int(5)}},
            *director_scope,
            cnetmod::orm::sql_dialect::mysql);
        const bool agg_ok = mysql_agg.has_value() &&
            mysql_agg->sql.find("tenant_id") < mysql_agg->sql.find("GROUP BY") &&
            mysql_agg->sql.find("dept_id") < mysql_agg->sql.find("GROUP BY") &&
            mysql_agg->sql.contains("HAVING COUNT(*) > ?") &&
            mysql_agg->parameters.size() == 6; // 2 original + 1 tenant + 3 depts
        expect.check(agg_ok, "MySQL GROUP BY + HAVING + SUM(CASE) injects RLS strictly before GROUP BY");

        // 6c. MySQL: Window function (ROW_NUMBER() OVER (PARTITION BY ...))
        const auto mysql_win = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::query,
            {.sql = "SELECT o.id, ROW_NUMBER() OVER (PARTITION BY o.dept_id ORDER BY o.id DESC) AS rn "
                    "FROM pyramid_order o "
                    "WHERE o.status = ?",
                .parameters = {cnetmod::orm::param_value::from_string("open")}},
            *director_scope,
            cnetmod::orm::sql_dialect::mysql);
        expect.check(
            mysql_win.has_value() &&
                mysql_win->sql.contains("OVER (PARTITION BY o.dept_id ORDER BY o.id DESC)") &&
                mysql_win->sql.contains("tenant_id") && mysql_win->parameters.size() == 5,
            "MySQL window function OVER (PARTITION BY ...) preserves syntax with dual-axis RLS");

        // 6d. PostgreSQL ($1..$N): LEFT JOIN + GROUP BY + ORDER BY + LIMIT/OFFSET
        const auto pg_agg = saas::apply_join_dual_axis_rls(
            {.sql = "SELECT o.dept_id, COUNT(*) AS total "
                    "FROM pyramid_order o "
                    "LEFT JOIN sys_dept d ON d.dept_id = o.dept_id "
                    "WHERE o.status = $1 "
                    "GROUP BY o.dept_id "
                    "ORDER BY total DESC LIMIT $2 OFFSET $3",
                .parameters =
                    {cnetmod::orm::param_value::from_string("open"),
                        cnetmod::orm::param_value::from_int(20),
                        cnetmod::orm::param_value::from_int(0)}},
            *director_scope,
            {.primary_alias = "o", .left_joined_tenant_aliases = {"d"}},
            cnetmod::orm::sql_dialect::postgresql);
        const bool pg_ok = pg_agg.has_value() && !pg_agg->sql.contains('?') && pg_agg->sql.contains("$4") &&
            pg_agg->sql.contains("$8") && pg_agg->sql.find("o.tenant_id") < pg_agg->sql.find("GROUP BY") &&
            pg_agg->sql.find("d.tenant_id IS NULL OR d.tenant_id") < pg_agg->sql.find("GROUP BY") &&
            pg_agg->sql.find("o.dept_id") < pg_agg->sql.find("GROUP BY") && pg_agg->parameters.size() == 8;
        expect.check(
            pg_ok,
            "PostgreSQL JOIN + GROUP BY + LIMIT uses $4..$8 placeholders (zero '?') before GROUP BY");

        // 6e. PostgreSQL UPDATE read/write split (director writes only dept 10, not child 11/12)
        const auto pg_update = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::update,
            {.sql = "UPDATE pyramid_order SET status = $1 WHERE id = $2",
                .parameters =
                    {cnetmod::orm::param_value::from_string("closed"),
                        cnetmod::orm::param_value::from_int(1)}},
            *director_scope,
            cnetmod::orm::sql_dialect::postgresql);
        expect.check(
            pg_update.has_value() && !pg_update->sql.contains('?') &&
                pg_update->sql.contains("tenant_id") && pg_update->sql.contains("dept_id") &&
                pg_update->parameters.size() == 4, // status, id, tenant(2), writable_dept(10) only!
            "PostgreSQL UPDATE enforces writable-only dept set (read/write split, $N placeholders)");

        // 6f. PostgreSQL INSERT: valid own dept passes; forged child dept rejected fail-closed
        const auto pg_insert_ok = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::insert,
            {.sql = "INSERT INTO pyramid_order (tenant_id, dept_id, owner_id, status) VALUES ($1, $2, $3, "
                    "$4)",
                .parameters =
                    {cnetmod::orm::param_value::from_int(2),
                        cnetmod::orm::param_value::from_int(10),
                        cnetmod::orm::param_value::from_int(200),
                        cnetmod::orm::param_value::from_string("open")}},
            *director_scope,
            cnetmod::orm::sql_dialect::postgresql);
        const auto pg_insert_forged_dept = saas::apply_dual_axis_rls<test_models::pyramid_order_record>(
            cnetmod::orm::sql_operation::insert,
            {.sql = "INSERT INTO pyramid_order (tenant_id, dept_id, owner_id, status) VALUES ($1, $2, $3, "
                    "$4)",
                .parameters =
                    {cnetmod::orm::param_value::from_int(2),
                        cnetmod::orm::param_value::from_int(11), // readable child, NOT writable!
                        cnetmod::orm::param_value::from_int(200),
                        cnetmod::orm::param_value::from_string("open")}},
            *director_scope,
            cnetmod::orm::sql_dialect::postgresql);
        expect.check(
            pg_insert_ok.has_value() && !pg_insert_forged_dept.has_value(),
            "PostgreSQL INSERT allows writable dept 10 and fail-closed rejects non-writable child dept 11");

        // 6g. Console executable SQL debug renderer (MySQL `?` & PostgreSQL `$1..$N`)
        const auto rendered = cnetboot::framework::format_executable_sql(
            {"SELECT '{}' AS literal, {} AS value", {cnetmod::orm::param_value::from_int(42)}});
        expect.check(
            rendered == "SELECT '{}' AS literal, 42 AS value",
            "executable SQL understands native MySQL placeholders");
        cnetmod::orm::interceptor_chain chain{
            [](const cnetmod::orm::parameterized_query&) -> std::function<void()> {
                throw std::runtime_error("observer unavailable");
            }
        };
        cnetmod::orm::interceptor_chain::observation scope;
        chain.observe({"SELECT 1", {}}, scope);
        expect.check(!scope.finish, "diagnostic callback failure cannot interrupt ORM execution");
        const auto mysql_exec = cnetboot::framework::format_executable_sql(
            *mysql_join,
            cnetmod::orm::sql_dialect::mysql);
        const auto pg_exec = cnetboot::framework::format_executable_sql(
            *pg_agg,
            cnetmod::orm::sql_dialect::postgresql);
        expect.check(
            !mysql_exec.contains('?') && mysql_exec.contains("'open'") &&
                mysql_exec.contains("LIMIT 20 OFFSET 0") &&
                mysql_exec.contains("o.dept_id IN (10, 11, 12)") && !pg_exec.contains("$1") &&
                !pg_exec.contains("$4") && pg_exec.contains("'open'") &&
                pg_exec.contains("o.dept_id IN (10, 11, 12)"),
            "format_executable_sql renders copy-pasteable SQL for both MySQL and PostgreSQL");
    }
}

void check_path_traversal_defense(checklist& expect)
{
    // 1. Strict whitelist rejects all classic path-injection / encoding / CRLF / Windows device vectors
    const std::array<std::string_view, 12> malicious_keys{
        "../etc/passwd",
        "a/../../etc/shadow",
        "%2e%2e%2fetc/passwd",
        "C:\\Windows\\win.ini",
        "file.txt::$DATA",
        "reports/2026\r\nX-Injected: 1",
        "/etc/passwd",
        "docs//secret.txt",
        "docs/./secret.txt",
        "CON.txt",
        "sub/NUL",
        "a/b/c/d/e/f/g/h/i/j/k/l/m/n/o/p/q/too_deep.txt",
    };
    bool all_rejected = true;
    for (const auto key : malicious_keys)
    {
        if (storage::is_safe_object_key(key))
            all_rejected = false;
    }
    const std::string nul_key = std::string{"valid"} + '\0' + ".txt";
    expect.check(
        all_rejected && !storage::is_safe_object_key(nul_key) &&
            !storage::is_safe_tenant_segment("../evil") && !storage::is_safe_tenant_segment("tenant/a") &&
            storage::is_safe_tenant_segment("tenant_a-1") &&
            storage::is_safe_object_key("invoices/2026/inv_001.pdf"),
        "path_guard rejects all 13 path-injection vectors and accepts clean tenant/object keys");

    // 2. Real filesystem symlink escape defense
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec) / "cnetboot_path_guard_test";
    std::filesystem::remove_all(base, ec);
    const auto storage_root = base / "storage";
    const auto tenant_dir = storage_root / "tenant-a";
    const auto outside_secret = base / "outside_secret.txt";
    std::filesystem::create_directories(tenant_dir, ec);
    {
        std::ofstream out{outside_secret};
        out << "TOP_SECRET_OUTSIDE_ROOT";
    }
    const auto evil_link = tenant_dir / "escape.txt";
    std::filesystem::create_symlink(outside_secret, evil_link, ec);
    if (!ec)
    {
        const auto resolved = storage::resolve_confined_path(storage_root, "tenant-a", "escape.txt");
        expect.check(
            !resolved.has_value() && resolved.error() == error_code::auth_forbidden,
            "resolve_confined_path blocks symlink escape outside tenant root");
    }
    const auto safe_resolved = storage::resolve_confined_path(storage_root, "tenant-a", "docs/report.pdf");
    expect.check(
        safe_resolved.has_value(),
        "resolve_confined_path accepts legitimate confined tenant object path");
    std::filesystem::remove_all(base, ec);
}

void check_preflight_bit_contracts(checklist& expect)
{
    namespace health = cnetboot::framework::health;

    cnetmod::http::router routes;
    web::api_router api{routes};
    api.get_json(
        {.path = "/api/v1/demo/health-item",
            .summary = "Demo",
            .operation_id = "demoHealthItem",
            .tag = "demo",
            .permission = "demo:health:read"},
        [](cnetmod::http::request_context&) -> cnetmod::task<web::api_result> {
            co_return cnetmod::json::object({{"ok", true}});
        });

    // 1. prod_durable MUST fail-closed on weak JWT, wildcard CORS, or missing durable stores
    const auto fail_report = health::run_preflight_checks({
        .profile = health::runtime_profile::prod_durable,
        .jwt_secret = "short",
        .cors_allow_origins = {"*"},
        .durable_saas_store = false,
        .durable_billing_store = false,
        .durable_gas_bank = false,
        .routes = &routes,
    });
    expect.check(
        !fail_report.ok() && fail_report.failure_count() == 3 && fail_report.to_text().contains("FAIL") &&
            fail_report.to_text().contains("wildcard '*'"),
        "prod_durable preflight fails closed on weak JWT, wildcard CORS, and in-memory stores");

    // 2. dev_memory permits local dev defaults without failing boot
    const auto dev_report = health::run_preflight_checks({
        .profile = health::runtime_profile::dev_memory,
        .jwt_secret = "dev-secret",
        .cors_allow_origins = {"*"},
        .durable_saas_store = false,
        .durable_billing_store = false,
        .durable_gas_bank = false,
        .routes = &routes,
    });
    expect.check(
        dev_report.ok() && dev_report.failure_count() == 0,
        "dev_memory preflight allows local developer defaults with non-fatal warnings");

    // 3. Fully-wired prod_durable passes and emits structured JSON report
    const auto prod_ok = health::run_preflight_checks({
        .profile = health::runtime_profile::prod_durable,
        .jwt_secret = "0123456789abcdef0123456789abcdef_prod_key",
        .cors_allow_origins = {"https://app.cnetboot.dev"},
        .durable_saas_store = true,
        .durable_billing_store = true,
        .durable_gas_bank = true,
        .durable_object_storage = true,
        .routes = &routes,
    });
    const auto report_json = cnetmod::json::write_document(prod_ok.to_json()).value_or("");
    expect.check(
        prod_ok.ok() && prod_ok.failure_count() == 0 &&
            report_json.contains("\"profile\":\"prod_durable\"") && report_json.contains("\"ok\":true"),
        "prod_durable preflight passes when all security and durable contracts hold");
}

class stub_llm_service final : public cnetboot::ai::llm_service
{
public:
    [[nodiscard]] auto complete(const cnetboot::ai::llm_request&)
        -> cnetmod::task<std::expected<cnetboot::ai::llm_completion, error_code>> override
    {
        co_return cnetboot::ai::llm_completion{
            .content = "hello from pro model",
            .reasoning_content = "step-by-step reasoning",
            .tokens_in = 1000,
            .tokens_out = 2000,
        };
    }
};

void check_commercial_loop_e2e(checklist& expect)
{
    namespace ai = cnetboot::ai;

    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({
        .tenant_id = "acme",
        .plan = "free",
        .allow_thinking = false,
        .allow_fast_mode = false,
        .max_concurrent_streams = 1,
    });

    auto bank = std::make_shared<saas::in_memory_gas_bank>();
    saas::event_spine events;
    std::vector<std::string> published_topics;
    events.add_reactor({
        .name = "test-event-spy",
        .topic_pattern = "billing.*",
        .handler = [&](const saas::tenant_event& ev) -> cnetmod::task<bool> {
            published_topics.push_back(ev.event_type);
            co_return true;
        },
    });

    billing::payment_rail_registry rails;
    rails.register_rail(
        std::make_shared<billing::stripe_payment_rail>(billing::stripe_rail_config{
            .api_key = "sk_test_loop",
            .webhook_secret = "whsec_loop",
            .transport = [](const billing::gateway_http_request& req)
                -> cnetmod::task<std::expected<billing::gateway_http_response, std::string>> {
                if (req.url.ends_with("/checkout/sessions"))
                    co_return billing::gateway_http_response{
                        200,
                        R"({"id":"cs_loop_1","url":"https://checkout.test/1"})"
                    };
                co_return billing::gateway_http_response{200, R"({"id":"re_loop_1","status":"succeeded"})"};
            },
        }));

    billing::billing_engine engine{
        rails,
        capsules.get(),
        [bank](std::string_view tid, std::int64_t gas) { bank->credit(tid, gas); },
        &events,
    };
    engine.set_gas_clawback(
        [bank](std::string_view tid, std::int64_t gas) { (void)bank->clawback(tid, gas); });

    int persisted_invoices = 0;
    int persisted_subs = 0;
    int persisted_refunds = 0;
    int persisted_journals = 0;
    int persisted_capsules = 0;
    engine.set_persistence_sink({
        .commit_checkout = [&](const billing::invoice_record& inv,
                               const billing::subscription_record& sub,
                               const auto&) -> cnetmod::task<std::expected<void, error_code>> {
            if (inv.subscription_id != sub.subscription_id)
                co_return std::unexpected{error_code::request_invalid_argument};
            ++persisted_invoices;
            ++persisted_subs;
            co_return {};
        },
        .save_invoice =
            [&](const billing::invoice_record&) -> cnetmod::task<std::expected<void, std::string>> {
            ++persisted_invoices;
            co_return {};
        },
        .save_subscription =
            [&](const billing::subscription_record&) -> cnetmod::task<std::expected<void, std::string>> {
            ++persisted_subs;
            co_return {};
        },
        .save_refund =
            [&](const billing::refund_record&) -> cnetmod::task<std::expected<void, std::string>> {
            ++persisted_refunds;
            co_return {};
        },
        .append_journal =
            [&](const billing::journal_entry&) -> cnetmod::task<std::expected<void, std::string>> {
            ++persisted_journals;
            co_return {};
        },
        .save_capsule =
            [&](const saas::tenant_capsule&) -> cnetmod::task<std::expected<void, std::string>> {
            ++persisted_capsules;
            co_return {};
        },
    });

    engine.register_plan({
        .plan_id = "pro",
        .name = "Pro Plan",
        .interval_days = 30,
        .price = {.minor = 9900, .currency = "CNY"},
        .included_gas = 50'000,
        .capsule_template = {
            .plan = "pro",
            .allow_thinking = true,
            .allow_fast_mode = true,
            .max_concurrent_streams = 4,
        },
    });

    ai::metered_llm_service metered_llm{
        std::make_shared<stub_llm_service>(),
        capsules,
        bank,
        {.default_tenant = "acme", .default_estimated_gas = 100, .strict_tenant_capsule = true},
    };

    // 1. Free tenant attempting fast mode is rejected with auth_forbidden
    const auto free_blocked = cnetmod::sync_wait(metered_llm.complete({
        .tenant_id = "acme",
        .model = "gpt-5",
        .service_tier = "fast",
    }));
    expect.check(
        !free_blocked && free_blocked.error() == error_code::auth_forbidden,
        "commercial loop: free tenant fast-mode request blocked by metered_llm_service");

    // 2. Checkout Pro plan -> persists subscription & invoice
    const auto scope = *saas::tenant_scope_issuer::issue_from_store(*capsules, "acme");
    const auto checkout = cnetmod::sync_wait(
        engine.create_subscription_checkout(scope, "pro", "stripe", "idem-loop-1", "https://app.test/ok"));
    expect.check(
        checkout.has_value() && persisted_subs == 1 && persisted_invoices == 1,
        "commercial loop: checkout persists subscription and invoice via settlement_mapper");

    // 3. Payment webhook settles -> upgrades capsule to pro, credits 50,000 gas, writes journal & event
    const auto paid = cnetmod::sync_wait(engine.ingest_fact({
        .rail_name = "stripe",
        .provider_event_id = "evt_loop_paid_1",
        .kind = billing::payment_fact_kind::payment_succeeded,
        .invoice_id = checkout->invoice.invoice_id,
        .amount = {.minor = 9900, .currency = "CNY"},
    }));
    const auto pro_cap = capsules->find("acme");
    expect.check(
        paid.has_value() && paid->applied && pro_cap && pro_cap->plan == "pro" &&
            pro_cap->allow_fast_mode && bank->balance("acme") == 50'000 && persisted_journals == 1 &&
            persisted_capsules == 1 && !published_topics.empty() &&
            published_topics.front() == "billing.invoice.paid",
        "commercial loop: payment upgrades capsule, credits gas, persists ledger, and emits event");

    // 4. Upgraded Pro tenant succeeds on fast-mode + thinking request and deducts exact gas
    const auto pro_reply = cnetmod::sync_wait(metered_llm.complete({
        .tenant_id = "acme",
        .model = "gpt-5",
        .thinking_enabled = true,
        .service_tier = "fast",
    }));
    const auto gas_after_chat = bank->balance("acme");
    expect.check(
        pro_reply.has_value() && pro_reply->content == "hello from pro model" && gas_after_chat < 50'000 &&
            gas_after_chat > 0,
        "commercial loop: pro tenant LLM call succeeds and settles exact gas deduction");

    // 5. Full refund with immediate_downgrade -> persists refund/journal, downgrades to free, clamps gas to 0
    const auto refund = cnetmod::sync_wait(engine.request_refund(
        scope,
        checkout->invoice.invoice_id,
        9900,
        "customer_requested",
        billing::clawback_policy::immediate_downgrade,
        "idem-refund-loop-1"));
    const auto downgraded_cap = capsules->find("acme");
    expect.check(
        refund.has_value() && downgraded_cap && downgraded_cap->plan == "free" &&
            !downgraded_cap->allow_fast_mode && bank->balance("acme") == 0 && persisted_refunds >= 1 &&
            persisted_journals == 2 && persisted_capsules == 2,
        "commercial loop: refund persists contra-journal, downgrades capsule, and safely clamps gas to 0");

    // 6. Post-refund fast-mode call is immediately rejected again
    const auto post_refund_blocked = cnetmod::sync_wait(metered_llm.complete({
        .tenant_id = "acme",
        .model = "gpt-5",
        .service_tier = "fast",
    }));
    expect.check(
        !post_refund_blocked && post_refund_blocked.error() == error_code::auth_forbidden,
        "commercial loop: post-refund tenant immediately loses fast-mode entitlement");
}

void check_tenant_dogfooding_webhook_and_lifecycle(checklist& expect)
{
    cnetmod::http::router routes;
    auto openapi = std::make_shared<web::openapi_builder>();
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({.tenant_id = "acme", .plan = "enterprise"});
    capsules->put({.tenant_id = "globex", .plan = "enterprise"});

    auto vault = std::make_shared<cnetboot::security::secret_vault>();
    (void)vault->add_passphrase_key("k1", "test-vault-master-key-32-bytes-long", true);

    auto store = std::make_shared<tenant::webhook_resource_store>();
    std::string delivered_to;
    auto dispatcher = std::make_shared<tenant::webhook_dispatcher>(
        [&](const tenant::webhook_delivery& delivery) -> cnetmod::task<bool> {
            delivered_to = delivery.endpoint_url;
            co_return true;
        });
    auto lifecycle = std::make_shared<saas::tenant_lifecycle_coordinator>();
    std::error_code tmp_ec;
    const auto storage_dir = std::filesystem::temp_directory_path(tmp_ec) /
        "cnetboot_tenant_dogfood_storage";
    std::filesystem::remove_all(storage_dir, tmp_ec);
    auto storage = std::make_shared<storage::local_object_storage>(storage_dir);

    {
        web::api_router api{routes, openapi, capsules};
        tenant::bind_webhook(
            {api, std::make_shared<cnetboot::tenant::webhook_resource_service>(store, dispatcher, vault)});
        tenant::bind_lifecycle(
            {api, std::make_shared<cnetboot::tenant::tenant_lifecycle_service>(lifecycle, storage)});
        tenant::bind_file({api, std::make_shared<cnetboot::tenant::file_service>(storage)});
    }

    cnetboot::framework::tenant::tenant_options topts{
        .enabled = true,
        .require_header = false,
        .header_name = "X-Tenant-Id",
        .default_tenant = "acme"
    };
    std::vector<cnetmod::http::middleware_fn> mw;
    mw.push_back(cnetboot::framework::tenant::tenant_middleware(topts));
    web::test_client client{routes, std::move(mw)};

    // 1. Create webhook -> signingSecret is sealed by secret_vault (never stored in plaintext)
    const auto created = client.post_json(
        "/api/v1/saas/webhooks",
        cnetmod::json::object({
            {"endpointUrl", "https://hooks.acme.test/events"},
            {"signingSecret", "whsec_super_secret_plaintext"},
        }),
        {{"X-Tenant-Id", "acme"}});
    const auto stored = cnetmod::sync_wait(store->find("acme", "whsub-acme"));
    expect.check(
        created.status == 201 && stored && stored->has_value() &&
            (*stored)->encrypted_secret.starts_with("v1:k1:") &&
            !(*stored)->encrypted_secret.contains("whsec_super_secret_plaintext"),
        "tenant webhook create seals signingSecret via secret_vault AES-256-GCM envelope");

    // 2. GET via resource_engine enforces field firewall (never leaks encrypted_secret) & tenant RLS
    const auto got = client.get("/api/v1/saas/webhooks/whsub-acme", {{"X-Tenant-Id", "acme"}});
    const auto cross = client.get("/api/v1/saas/webhooks/whsub-acme", {{"X-Tenant-Id", "globex"}});
    expect.check(
        got.status == 200 && got.body.contains("hooks.acme.test") &&
            !got.body.contains("encrypted_secret") && !got.body.contains("v1:k1:") && cross.status == 404,
        "tenant webhook resource_engine hides encrypted_secret and enforces cross-tenant 404");

    const auto scope = *saas::tenant_scope_issuer::issue_from_store(*capsules, "acme");
    auto deliver = [&](std::string_view event) {
        return cnetmod::sync_wait(dispatcher->dispatch(scope, event, "{}"));
    };
    const auto hook = "/api/v1/saas/webhooks/whsub-acme";
    const auto empty_page = client.get("/api/v1/saas/webhooks?page=2&pageSize=1");
    expect.check(
        empty_page.body.contains(R"("items":[])") && empty_page.body.contains(R"("total":1)"),
        "webhook pagination slices rows without changing the filtered total");
    std::barrier start{2};
    int first_status{}, second_status{};
    auto patch = [&](std::string body, int& status) {
        start.arrive_and_wait();
        status =
            client.request("PATCH", hook, std::move(body), {{"Content-Type", "application/json"}}).status;
    };
    {
        std::jthread first{patch, R"({"endpoint_url":"https://new.acme.test"})", std::ref(first_status)};
        std::jthread second{patch, R"({"events_json":"[\"paid\"]"})", std::ref(second_status)};
    }
    expect.check(
        first_status == 200 && second_status == 200 && deliver("paid") == 1 && deliver("unrelated") == 0 &&
            delivered_to == "https://new.acme.test",
        "concurrent PATCH preserves both webhook routing and event filters");
    if (web::wire::enabled())
    {
        auto patch = web::wire::encode({{1, std::uint64_t{0}}, {4, std::string{"whsub-acme"}}});
        std::string frame(5, char{});
        frame[4] = static_cast<char>(patch.size());
        auto disabled = client.request(
            "POST",
            "/cnetboot.v1.SaasService/WebhookUpdate",
            frame + patch,
            {{"Content-Type", "application/grpc"}},
            true);
        expect.check(
            disabled.body.contains("new.acme.test") && !disabled.body.contains("v1:k1:") &&
                deliver("paid") == 0,
            "binary gRPC update disables the live subscription without exposing secrets");
    }
    const auto resumed =
        client.request("PATCH", hook, R"({"enabled":1})", {{"Content-Type", "application/json"}});
    const auto denied = client.request("DELETE", hook, {}, {{"X-Tenant-Id", "globex"}});
    expect.check(
        resumed.status == 200 && denied.status == 404 && deliver("paid") == 1,
        "another tenant cannot remove an active webhook");
    expect.check(
        client.request("DELETE", hook).status == 200 && deliver("paid") == 0 &&
            client.get(hook).status == 404,
        "delete removes the stored row and stops future deliveries");

    // 3. Tenant lifecycle suspend & compliance export endpoints
    const auto suspended = client.post_json(
        "/api/v1/saas/tenants/suspend",
        cnetmod::json::object({}),
        {{"X-Tenant-Id", "acme"}});
    const auto exported = client.post_json(
        "/api/v1/saas/tenants/export",
        cnetmod::json::object({}),
        {{"X-Tenant-Id", "acme"}});
    expect.check(
        suspended.status == 200 && suspended.body.contains("\"suspended\":true") &&
            exported.status == 200 && exported.body.contains("exports/tenant-acme-"),
        "tenant lifecycle suspend & compliance export endpoints operate end-to-end");

    // 4. Per-endpoint pagination bounds guard (webhook list enforces max_size=50 strictly -> 400)
    const auto webhook_ok = client.get(
        "/api/v1/saas/webhooks?page=1&pageSize=20",
        {{"X-Tenant-Id", "acme"}});
    const auto webhook_oversized = client.get(
        "/api/v1/saas/webhooks?page=1&pageSize=51",
        {{"X-Tenant-Id", "acme"}});
    const auto huge_size = web::query::strict_page("page=1&pageSize=100000");
    const auto deep_offset = web::query::strict_page("page=50000&pageSize=100");
    const auto clamped = web::query::page("page=50000&pageSize=100000");
    expect.check(
        webhook_ok.status == 200 && webhook_oversized.status == 400 && !huge_size &&
            huge_size.error() == error_code::request_invalid_argument && !deep_offset &&
            deep_offset.error() == error_code::request_invalid_argument &&
            clamped.page_size == cnetboot::framework::pagination::max_page_size &&
            clamped.offset() <= cnetboot::framework::pagination::max_page_offset,
        "per-endpoint page_bounds & strict_pagination protect DB from oversized/deep-offset queries");

    // 5. Fail-closed config validators for storage (S3), OIDC, and billing rails
    namespace cfg = cnetboot::framework::config;
    const auto s3_missing = cfg::validate_storage_options({.backend = "s3"});
    const auto s3_valid = cfg::validate_storage_options({
        .backend = "s3",
        .s3_endpoint = "http://minio:9000",
        .s3_bucket = "cnetboot",
        .s3_access_key_id = "ak",
        .s3_secret_access_key = "sk",
    });
    const auto wechat_bad_key = cfg::validate_billing_options({
        .wechat_pay = {.enabled = true, .mch_id = "m1", .app_id = "a1", .api_v3_key = "short"},
    });
    const auto stripe_valid = cfg::validate_billing_options({
        .stripe = {.enabled = true, .api_key = "sk_live", .webhook_secret = "whsec_live"},
    });
    const auto oidc_dup = cfg::validate_oidc_options({
        .providers = {
            {.name = "feishu", .authorize_url = "https://a", .client_id = "c", .redirect_uri = "https://r"},
            {.name = "feishu", .authorize_url = "https://b", .client_id = "c", .redirect_uri = "https://r"},
        },
    });
    expect.check(
        !s3_missing && s3_valid.has_value() && !wechat_bad_key && stripe_valid.has_value() && !oidc_dup,
        "storage/billing/oidc YAML validators enforce fail-closed production invariants");
    std::filesystem::remove_all(storage_dir, tmp_ec);
}

void check_outbound_http_and_lifecycle(checklist& expect)
{
    // 1. SSRF URL guard blocks loopback, RFC1918, cloud metadata, IPv6 loopback, non-HTTP schemes
    expect.check(
        !web::validate_outbound_url("http://127.0.0.1:8080/hook") &&
            !web::validate_outbound_url("http://169.254.169.254/latest/meta-data/") &&
            !web::validate_outbound_url("http://10.0.0.5/internal") &&
            !web::validate_outbound_url("http://localhost:9000/bucket") &&
            !web::validate_outbound_url("http://[::1]/admin") &&
            !web::validate_outbound_url("file:///etc/passwd") &&
            web::validate_outbound_url("https://api.stripe.com/v1/checkout/sessions").has_value() &&
            web::validate_outbound_url("http://127.0.0.1:9000/cnetboot", true).has_value(),
        "outbound_http_client enforces SSRF private-network guard with explicit opt-in for S3");

    // 2. Retry on 503 + automatic W3C traceparent propagation
    int attempts = 0;
    std::string seen_traceparent;
    web::outbound_http_client http{
        nullptr,
        {.default_max_retries = 2},
        [&attempts, &seen_traceparent](const web::outbound_http_request& req)
            -> cnetmod::task<std::expected<web::outbound_http_response, std::string>> {
            ++attempts;
            if (const auto it = req.headers.find("traceparent"); it != req.headers.end())
                seen_traceparent = it->second;
            if (attempts == 1)
                co_return web::outbound_http_response{.status_code = 503, .body = "busy"};
            co_return web::outbound_http_response{.status_code = 200, .body = "ok"};
        },
    };
    const auto resp = cnetmod::sync_wait(http.send({
        .method = "POST",
        .url = "https://hooks.example.com/events",
        .body = "{\"ok\":true}",
        .traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
    }));
    expect.check(
        resp.has_value() && resp->status_code == 200 && attempts == 2 &&
            seen_traceparent == "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
        "outbound_http_client retries transient 5xx and propagates W3C traceparent");

    // 3. Outbox wildcard '*' relay handler dispatches arbitrary domain events
    auto store = std::make_shared<cnetboot::framework::outbox::in_memory_outbox_store>();
    cnetboot::framework::outbox::outbox_relay relay{store};
    std::string relayed_event;
    relay.register_handler(
        "*",
        [&relayed_event](const cnetboot::framework::outbox::outbox_event& ev)
            -> cnetmod::task<std::expected<void, std::string>> {
            relayed_event = ev.event_type;
            co_return {};
        });
    (void)cnetmod::sync_wait(store->append({
        .tenant_id = "acme",
        .aggregate_type = "billing",
        .aggregate_id = "inv-1",
        .event_type = "billing.invoice.paid",
        .payload_json = "{}",
        .next_attempt_at_ms = 1,
    }));
    const auto rep = cnetmod::sync_wait(relay.poll_once(100));
    expect.check(
        rep.has_value() && rep->dispatched == 1 && relayed_event == "billing.invoice.paid",
        "outbox_relay wildcard '*' handler dispatches domain events");

    // 4. Cold-start hydration restores API keys & workspace invites across simulated restarts
    auto keys_before = std::make_shared<tenant::api_key_store>();
    saas::tenant_capsule_store caps;
    caps.put({.tenant_id = "acme", .plan = "pro"});
    const auto scope = *saas::tenant_scope_issuer::issue_from_store(caps, "acme");
    const auto issued = cnetmod::sync_wait(keys_before->issue(scope, "ci-bot", {"saas:read"}));

    struct unavailable_mapper final : tenant::api_key_mapper, tenant::invite_mapper
    {
        auto save_api_key(const tenant::saas_api_key_record&)
            -> cnetmod::task<std::expected<void, std::string>>
        {
            co_return std::unexpected{"write failed"};
        }
        auto save_invite(const tenant::saas_workspace_invite_record&)
            -> cnetmod::task<std::expected<void, std::string>>
        {
            co_return std::unexpected{"write failed"};
        }
    };
    tenant::api_key_service failed{keys_before, std::make_shared<unavailable_mapper>()};
    auto pending = tenant::api_key_store::prepare_issue(scope, "pending", {"saas:read"});
    expect.check(
        !cnetmod::sync_wait(failed.issue(pending)) &&
            !cnetmod::sync_wait(keys_before->find_by_id(pending.record.key_id)),
        "failed insert does not publish an API key");
    expect.check(
        !cnetmod::sync_wait(failed.revoke(scope, issued.record.key_id)) &&
            cnetmod::sync_wait(keys_before->authenticate(issued.plaintext)).has_value(),
        "failed revoke leaves the committed state intact");
    auto directory = std::make_shared<saas::workspace_directory>();
    tenant::workspace_service failed_invites{directory, std::make_shared<unavailable_mapper>()};
    auto pending_invite = saas::workspace_directory::prepare_create_invite(
        scope,
        "test@example.org",
        "member",
        7,
        60000,
        1000);
    expect.check(
        !cnetmod::sync_wait(failed_invites.invite(pending_invite)) &&
            !cnetmod::sync_wait(directory->accept_invite(pending_invite.token, 42, 2000)),
        "failed invite remains unpublished");

    tenant::api_key_store keys_after_restart;
    cnetmod::sync_wait(keys_after_restart.hydrate(issued.record));
    const auto authed = cnetmod::sync_wait(keys_after_restart.authenticate(issued.plaintext));

    saas::workspace_directory ws_before;
    const auto inv = cnetmod::sync_wait(
        ws_before.create_invite(scope, "alice@acme.test", "admin", 7, 60'000, 1000));
    saas::workspace_directory ws_after_restart;
    cnetmod::sync_wait(ws_after_restart.hydrate_invite(inv));
    const auto accepted = cnetmod::sync_wait(ws_after_restart.accept_invite(inv.token, 42, 2000));
    expect.check(
        authed.has_value() && authed->tenant_id == "acme" && accepted.has_value() &&
            accepted->role == "admin" && accepted->dept_id == 7,
        "tenant API keys and workspace invites survive cold-start hydration across restarts");

    // 5. Async/scheduled MQ options validation & publish/consume/requeue semantics
    namespace cfg = cnetboot::framework::config;
    namespace mq = cnetboot::framework::mq;
    const auto mq_bad = cfg::validate_mq_options({.backend = "pulsar"});
    const auto mq_kafka_no_url = cfg::validate_mq_options({.backend = "kafka"});
    const auto mq_redis_ok = cfg::validate_mq_options({.backend = "redis_stream"});
    const auto mq_kafka_ok = cfg::validate_mq_options({.backend = "kafka", .broker_url = "kafka:9092"});
    const auto mq_redis_missing_client = mq::make_message_queue({.backend = "redis_stream"}, nullptr);
    const auto mq_outbox = mq::make_message_queue({.backend = "outbox"});

    mq::in_memory_message_queue mem_q;
    const auto pub_id = cnetmod::sync_wait(mem_q.publish({
        .topic = "events",
        .tenant_id = "acme",
        .event_type = "billing.invoice.paid",
        .payload_json = "{\"amount\":9900}",
    }));
    int fail_once = 0;
    std::string consumed_event;
    const auto first_try = cnetmod::sync_wait(mem_q.consume_batch(
        "events",
        10,
        [&fail_once](const mq::mq_message&) -> cnetmod::task<std::expected<void, std::string>> {
            ++fail_once;
            co_return std::unexpected{"transient downstream failure"};
        }));
    const auto pending_after_nack = cnetmod::sync_wait(mem_q.pending_count("events"));
    const auto second_try = cnetmod::sync_wait(mem_q.consume_batch(
        "events",
        10,
        [&consumed_event](const mq::mq_message& m) -> cnetmod::task<std::expected<void, std::string>> {
            consumed_event = m.event_type;
            co_return {};
        }));
    expect.check(
        !mq_bad && !mq_kafka_no_url && mq_redis_ok.has_value() && mq_kafka_ok.has_value() &&
            !mq_redis_missing_client && mq_outbox.has_value() && pub_id.has_value() && first_try &&
            *first_try == 0 && pending_after_nack == 1 && second_try && *second_try == 1 &&
            consumed_event == "billing.invoice.paid" &&
            cnetmod::sync_wait(mem_q.pending_count("events")) == 0,
        "MQ config validators and publish/consume/requeue-on-failure operate cleanly");

    // 6. MySQL / PostgreSQL transient jitter retry helper (retries 2006/1213/40001; fails fast on 1062)
    namespace db = cnetboot::framework::db;
    int transient_attempts = 0;
    const auto recovered = cnetmod::sync_wait(
        db::retry_idempotent_db([&transient_attempts]() -> cnetmod::task<std::expected<int, std::string>> {
            ++transient_attempts;
            if (transient_attempts == 1)
                co_return std::unexpected{"MySQL error 2006: MySQL server has gone away"};
            co_return 42;
        }));
    int non_transient_attempts = 0;
    const auto failed_fast = cnetmod::sync_wait(
        db::retry_idempotent_db(
            [&non_transient_attempts]() -> cnetmod::task<std::expected<int, std::string>> {
                ++non_transient_attempts;
                co_return std::unexpected{"MySQL error 1062: Duplicate entry"};
            }));
    expect.check(
        db::is_transient_db_error("MySQL 2013 Lost connection during query") &&
            db::is_transient_db_error("SQLSTATE 40001 serialization failure") &&
            db::is_transient_db_error("SQLSTATE 57P01 admin shutdown") &&
            !db::is_transient_db_error("1062 Duplicate entry") && recovered.has_value() &&
            *recovered == 42 && transient_attempts == 2 && !failed_fast && non_transient_attempts == 1,
        "retry_idempotent_db retries MySQL/PG transient jitter and fails fast on constraint errors");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_s3_sigv4_storage(expect);
    check_payment_http_transport_and_oidc(expect);
    check_schema_reflection_and_crypto(expect);
    check_composable_resource_engine(expect);
    check_in_process_e2e_pipeline(expect);
    check_dual_axis_pyramid_rls(expect);
    check_path_traversal_defense(expect);
    check_preflight_bit_contracts(expect);
    check_commercial_loop_e2e(expect);
    check_tenant_dogfooding_webhook_and_lifecycle(expect);
    check_outbound_http_and_lifecycle(expect);
    return expect.report();
}
