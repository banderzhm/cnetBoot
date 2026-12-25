
import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.realtime_hub;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.controller.tenant_control_routes;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace security = cnetboot::security;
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
        std::println("framework_saas_production_adapters: {} checks, {} failures",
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

void check_secret_vault(checklist& expect)
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    security::secret_vault vault;
    expect.check(vault.add_passphrase_key("k1", "master-secret-v1").has_value(),
        "secret vault registers primary AES-256-GCM key");

    const auto sealed = vault.seal(acme, "sk-byok-live-9999");
    expect.check(sealed.has_value() && sealed->starts_with("v1:k1:"),
        "secret vault seals plaintext under primary key");

    const auto unsealed = vault.unseal(acme, *sealed);
    expect.check(unsealed.has_value() && *unsealed == "sk-byok-live-9999",
        "owning tenant unseals exact plaintext");

    const auto cross_tenant = vault.unseal(globex, *sealed);
    expect.check(!cross_tenant && cross_tenant.error() == error_code::auth_forbidden,
        "tenant-bound AAD rejects cross-tenant ciphertext transplantation");

    auto tampered = *sealed;
    tampered.back() = (tampered.back() == '0') ? '1' : '0';
    expect.check(!vault.unseal(acme, tampered).has_value(),
        "tampered GCM authentication tag is rejected");

    // Key rotation: add k2 as primary, unseal old k1 envelope, rewrap to k2.
    expect.check(vault.add_passphrase_key("k2", "master-secret-v2", true).has_value(),
        "key rotation adds new primary key k2");
    expect.check(vault.unseal(acme, *sealed) == "sk-byok-live-9999",
        "previous key k1 envelopes remain readable after rotation");
    const auto rewrapped = vault.rewrap(acme, *sealed);
    expect.check(rewrapped.has_value() && rewrapped->starts_with("v1:k2:") &&
            vault.unseal(acme, *rewrapped) == "sk-byok-live-9999",
        "rewrap migrates envelope to primary key k2 cleanly");
}

void check_realtime_hub_and_cluster_fanout(checklist& expect)
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    std::vector<saas::realtime_message> node_b_received;
    saas::realtime_hub node_b;
    auto sub_b = node_b.subscribe(acme, "jobs",
        [&node_b_received](const saas::realtime_message& msg) -> cnetmod::task<bool>
        {
            node_b_received.push_back(msg);
            co_return true;
        });

    saas::realtime_hub node_a{
        [&node_b](const saas::realtime_message& msg) -> cnetmod::task<void>
        {
            (void)co_await node_b.ingest_remote(msg);
            co_return;
        }};

    std::vector<saas::realtime_message> node_a_acme;
    std::vector<saas::realtime_message> node_a_globex;
    auto sub_a_acme = node_a.subscribe(acme, "jobs",
        [&node_a_acme](const saas::realtime_message& msg) -> cnetmod::task<bool>
        {
            node_a_acme.push_back(msg);
            co_return true;
        });
    auto sub_a_globex = node_a.subscribe(globex, "*",
        [&node_a_globex](const saas::realtime_message& msg) -> cnetmod::task<bool>
        {
            node_a_globex.push_back(msg);
            co_return true;
        });

    const auto local_delivered = cnetmod::sync_wait(
        node_a.publish_local(acme, "jobs", "job.completed", R"({"id":"job-1"})"));
    expect.check(local_delivered == 1 && node_a_acme.size() == 1 &&
            node_b_received.size() == 1 && node_a_globex.empty(),
        "realtime hub delivers to tenant subscribers across nodes without cross-tenant leakage");

    // Event spine -> realtime hub reactor integration.
    saas::event_spine spine;
    spine.add_reactor(saas::make_realtime_reactor(node_b, "jobs", "job.*"));
    const auto fanout = cnetmod::sync_wait(spine.publish(acme, {
        .event_type = "job.progress",
        .payload_json = R"({"progress":50})",
    }));
    expect.check(fanout.succeeded == 1 && node_b_received.size() == 2 &&
            node_b_received.back().event_type == "job.progress",
        "event spine reactor pushes events directly into realtime hub");

    sub_a_acme = {};
    expect.check(node_a.subscriber_count("acme") == 0,
        "RAII subscription handle unsubscribes on destruction");
}

void check_control_routes_and_openapi(checklist& expect)
{
    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    cnetboot::tenant::declare_tenant_control_routes(router, cnetboot::tenant::tenant_control_context{
        .capsules = std::make_shared<saas::tenant_capsule_store>(),
        .api_keys = std::make_shared<cnetboot::tenant::api_key_store>(),
        .webhooks = std::make_shared<cnetboot::tenant::webhook_dispatcher>(
            cnetboot::tenant::webhook_transport{}),
        .workspaces = std::make_shared<saas::workspace_directory>(),
        .jobs = std::make_shared<saas::async_job_runner>(),
        .openapi = openapi,
    });

    const auto spec_json =
        cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(spec_json.contains("\"/openapi.json\"") &&
            spec_json.contains("\"/api/v1/saas/api-keys\"") &&
            spec_json.contains("\"/api/v1/saas/webhooks\"") &&
            spec_json.contains("\"/api/v1/saas/workspaces/invites\"") &&
            spec_json.contains("\"/api/v1/saas/jobs/{id}\""),
        "SaaS control-plane routes register cleanly in OpenAPI 3.1 document");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_secret_vault(expect);
    check_realtime_hub_and_cluster_fanout(expect);
    check_control_routes_and_openapi(expect);
    return expect.report();
}
