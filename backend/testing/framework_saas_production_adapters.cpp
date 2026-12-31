import std;
import cnetboot.tenant.service.job_service;
import cnetboot.tenant.controller.workspace_controller;
import cnetboot.tenant.controller.api_key_controller;
import cnetboot.tenant.controller.file_controller;
import cnetboot.tenant.controller.job_controller;
import cnetboot.tenant.controller.webhook_controller;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.api_router;
import cnetboot.tenant.service.workspace_service;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetmod.protocol.http.semantics;
import cnetmod.core.buffer;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.realtime_hub;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.test_client;
import cnetboot.framework.web.file_transfer;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.file_service;
import cnetboot.tenant.service.webhook_resource_store;
import cnetboot.tenant.service.webhook_resource_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.controller.tenant_control_controller;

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
        std::println(
            "framework_saas_production_adapters: {} checks, {} failures",
            total_,
            failures_.size());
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
    expect.check(
        vault.add_passphrase_key("k1", "master-secret-v1").has_value(),
        "secret vault registers primary AES-256-GCM key");

    const auto sealed = vault.seal(acme, "sk-byok-live-9999");
    expect.check(
        sealed.has_value() && sealed->starts_with("v1:k1:"),
        "secret vault seals plaintext under primary key");

    const auto unsealed = vault.unseal(acme, *sealed);
    expect.check(
        unsealed.has_value() && *unsealed == "sk-byok-live-9999",
        "owning tenant unseals exact plaintext");

    const auto cross_tenant = vault.unseal(globex, *sealed);
    expect.check(
        !cross_tenant && cross_tenant.error() == error_code::auth_forbidden,
        "tenant-bound AAD rejects cross-tenant ciphertext transplantation");

    auto tampered = *sealed;
    tampered.back() = (tampered.back() == '0') ? '1' : '0';
    expect.check(!vault.unseal(acme, tampered).has_value(), "tampered GCM authentication tag is rejected");

    // Key rotation: add k2 as primary, unseal old k1 envelope, rewrap to k2.
    expect.check(
        vault.add_passphrase_key("k2", "master-secret-v2", true).has_value(),
        "key rotation adds new primary key k2");
    expect.check(
        vault.unseal(acme, *sealed) == "sk-byok-live-9999",
        "previous key k1 envelopes remain readable after rotation");
    const auto rewrapped = vault.rewrap(acme, *sealed);
    expect.check(
        rewrapped.has_value() && rewrapped->starts_with("v1:k2:") &&
            vault.unseal(acme, *rewrapped) == "sk-byok-live-9999",
        "rewrap migrates envelope to primary key k2 cleanly");
}

void check_realtime_hub_and_cluster_fanout(checklist& expect)
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    std::vector<saas::realtime_message> node_b_received;
    saas::realtime_hub node_b;
    auto sub_b = cnetmod::sync_wait(node_b.subscribe(
        acme,
        "jobs",
        [&node_b_received](const saas::realtime_message& msg) -> cnetmod::task<bool> {
            node_b_received.push_back(msg);
            co_return true;
        }));

    saas::realtime_hub node_a{[&node_b](const saas::realtime_message& msg) -> cnetmod::task<void> {
        (void)co_await node_b.ingest_remote(msg);
        co_return;
    }};

    std::vector<saas::realtime_message> node_a_acme;
    std::vector<saas::realtime_message> node_a_globex;
    auto sub_a_acme = cnetmod::sync_wait(node_a.subscribe(
        acme,
        "jobs",
        [&node_a_acme](const saas::realtime_message& msg) -> cnetmod::task<bool> {
            node_a_acme.push_back(msg);
            co_return true;
        }));
    auto sub_a_globex = cnetmod::sync_wait(node_a.subscribe(
        globex,
        "*",
        [&node_a_globex](const saas::realtime_message& msg) -> cnetmod::task<bool> {
            node_a_globex.push_back(msg);
            co_return true;
        }));

    const auto local_delivered = cnetmod::sync_wait(
        node_a.publish_local(acme, "jobs", "job.completed", R"({"id":"job-1"})"));
    expect.check(
        local_delivered == 1 && node_a_acme.size() == 1 && node_b_received.size() == 1 &&
            node_a_globex.empty(),
        "realtime hub delivers to tenant subscribers across nodes without cross-tenant leakage");

    // Event spine -> realtime hub reactor integration.
    saas::event_spine spine;
    spine.add_reactor(saas::make_realtime_reactor(node_b, "jobs", "job.*"));
    const auto fanout = cnetmod::sync_wait(spine.publish(
        acme,
        {
            .event_type = "job.progress",
            .payload_json = R"({"progress":50})",
        }));
    expect.check(
        fanout.succeeded == 1 && node_b_received.size() == 2 &&
            node_b_received.back().event_type == "job.progress",
        "event spine reactor pushes events directly into realtime hub");

    sub_a_acme = {};
    expect.check(
        cnetmod::sync_wait(node_a.subscriber_count("acme")) == 0,
        "RAII subscription handle unsubscribes on destruction");
}

void check_control_routes_and_openapi(checklist& expect)
{
    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({.tenant_id = "acme", .plan = "pro"});
    {
        web::api_router api{router, openapi, capsules};
        cnetboot::tenant::bind_api_key(
            {api,
                std::make_shared<cnetboot::tenant::api_key_service>(
                    std::make_shared<cnetboot::tenant::api_key_store>())});
        cnetboot::tenant::bind_webhook(
            {api,
                std::make_shared<cnetboot::tenant::webhook_resource_service>(
                    std::make_shared<cnetboot::tenant::webhook_resource_store>(),
                    std::make_shared<cnetboot::tenant::webhook_dispatcher>(
                        cnetboot::tenant::webhook_transport{}),
                    nullptr)});
        cnetboot::tenant::bind_workspace(
            {api,
                std::make_shared<cnetboot::tenant::workspace_service>(
                    std::make_shared<saas::workspace_directory>())});
        cnetboot::tenant::bind_job(
            {api,
                std::make_shared<cnetboot::tenant::job_service>(
                    std::make_shared<saas::async_job_runner>())});
    }

    web::test_client client{
        router,
        {cnetboot::framework::tenant::tenant_middleware({
            .enabled = true,
            .require_header = true,
            .header_name = "X-Tenant-ID",
            .default_tenant = "default",
        })}
    };
    const cnetmod::http::header_map headers{{"X-Tenant-ID", "acme"}, {"Content-Type", "application/json"}};
    const auto created = client.request("POST", "/api/v1/saas/api-keys", R"({"name":"test"})", headers);
    expect.check(
        created.status == 201 && created.body.contains("\"keyId\""),
        "API key controller creates a key with the injected service");
    const auto invited = client.request(
        "POST",
        "/api/v1/saas/workspaces/invites",
        R"({"email":"test@example.org"})",
        headers);
    expect.check(
        invited.status == 201 && invited.body.contains("\"token\"") && invited.body.contains("acme"),
        "workspace controller creates an invitation with the injected service");

    const auto spec_json = cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(
        !spec_json.contains("\"/openapi.json\"") && spec_json.contains("\"/api/v1/saas/api-keys\"") &&
            spec_json.contains("\"/api/v1/saas/webhooks\"") &&
            spec_json.contains("\"/api/v1/saas/workspaces/invites\"") &&
            spec_json.contains("\"/api/v1/saas/jobs/{id}\""),
        "SaaS control-plane routes register cleanly in OpenAPI 3.1 document");
}

void check_local_file_upload_download(checklist& expect)
{
    const auto temp_root = std::filesystem::temp_directory_path() / "cnetboot_file_routes_test";
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);

    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put(
        saas::tenant_capsule{
            .tenant_id = "acme",
            .plan = "pro",
        });
    capsules->put(
        saas::tenant_capsule{
            .tenant_id = "beta",
            .plan = "pro",
        });

    auto storage = std::make_shared<cnetboot::framework::storage::local_object_storage>(temp_root);
    auto openapi = std::make_shared<web::openapi_builder>();
    cnetmod::http::router router;
    {
        web::api_router api{router, openapi, capsules};
        cnetboot::tenant::bind_file({api, std::make_shared<cnetboot::tenant::file_service>(storage)});
    }

    const auto spec_json = cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(
        spec_json.contains("\"/api/v1/files\""),
        "file upload/download/delete routes appear in OpenAPI 3.1 document");

    web::test_client client{
        router,
        {
            cnetboot::framework::tenant::tenant_middleware({
                .enabled = true,
                .require_header = true,
                .header_name = "X-Tenant-ID",
                .default_tenant = "default",
            }),
        }
    };

    const std::string binary_payload{"\x00\x01\x02hello", 8};
    const auto uploaded = client.request(
        "PUT",
        "/api/v1/files?key=avatars/logo.bin",
        binary_payload,
        {{"X-Tenant-ID", "acme"}, {"Content-Type", "application/octet-stream"}});
    expect.check(
        uploaded.status == 201 && uploaded.body.contains("\"tenantId\":\"acme\"") &&
            uploaded.body.contains("\"key\":\"avatars/logo.bin\"") &&
            uploaded.body.contains("\"sizeBytes\":8"),
        "PUT /api/v1/files writes binary payload into local_object_storage");

    const auto downloaded =
        client.request("GET", "/api/v1/files?key=avatars/logo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(
        downloaded.status == 200 && downloaded.body == binary_payload &&
            downloaded.header("X-Content-Type-Options") == "nosniff" &&
            downloaded.header("Content-Disposition") == "attachment; filename=\"logo.bin\"",
        "GET /api/v1/files returns exact bytes with nosniff and attachment headers");

    const auto form = client.request(
        "PUT",
        "/api/v1/files?key=form.bin",
        "--cnb\r\nContent-Disposition: form-data; name=\"file\"; filename=\"form.bin\"\r\n"
        "Content-Type: application/octet-stream\r\n\r\n" +
            binary_payload + "\r\n--cnb--\r\n",
        {{"X-Tenant-ID", "acme"}, {"Content-Type", "multipart/form-data; boundary=cnb"}});
    expect.check(
        form.status == 201 &&
            client.request("GET", "/api/v1/files?key=form.bin", {}, {{"X-Tenant-ID", "acme"}}).body ==
                binary_payload,
        "form upload preserves embedded NUL bytes from request-owned storage");

    cnetmod::http::router broken;
    broken.get("/short", [](cnetmod::http::request_context& req) -> cnetmod::task<void> {
        web::send_attachment(
            req,
            "short.bin",
            2,
            [](std::uint64_t offset,
                std::uint64_t) -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>> {
                if (offset != 0)
                    co_return std::unexpected{error_code::upstream_unavailable};
                co_return std::vector<std::byte>{std::byte{65}};
            });
        co_return;
    });
    const auto short_read = web::test_client{broken}.get("/short");
    expect.check(
        short_read.stream_cancelled && short_read.body == "A" && !downloaded.stream_cancelled,
        "failed attachment read signals cancellation instead of successful EOF");

    const auto matched = router.match("PUT", "/api/v1/files");
    expect.check(
        matched && matched->request_stream &&
            matched->request_stream->max_bytes == cnetboot::tenant::file_service::max_upload_bytes,
        "PUT registers a bounded body stream on the actual router");
    auto incoming = std::make_shared<cnetmod::http::request_body_stream>();
    for (const auto text : {std::string_view{"one"}, std::string_view{"two"}})
    {
        const auto bytes = std::as_bytes(std::span{text.data(), text.size()});
        expect.check(incoming->push({bytes.begin(), bytes.end()}), "enqueue file data");
    }
    incoming->close();
    const auto streamed = client.request(
        "PUT",
        "/api/v1/files?key=stream.bin",
        {},
        {{"X-Tenant-ID", "acme"}},
        true,
        incoming);
    const auto get_streamed = [&] {
        return client.request("GET", "/api/v1/files?key=stream.bin", {}, {{"X-Tenant-ID", "acme"}});
    };
    expect.check(
        streamed.status == 201 && get_streamed().body == "onetwo",
        "binary stream preserves chunk order");
    auto interrupted = std::make_shared<cnetmod::http::request_body_stream>();
    interrupted->fail(std::make_error_code(std::errc::connection_reset));
    const auto failed = client.request(
        "PUT",
        "/api/v1/files?key=stream.bin",
        {},
        {{"X-Tenant-ID", "acme"}},
        true,
        interrupted);
    const auto oversized = client.request(
        "PUT",
        "/api/v1/files?key=stream.bin",
        "bad",
        {{"X-Tenant-ID", "acme"}, {"Content-Length", "10485761"}});
    expect.check(
        failed.status == 400 && oversized.status == 400 && get_streamed().body == "onetwo",
        "failed or oversized upload leaves committed data intact");

    auto scope = saas::tenant_scope_issuer::issue_from_store(*capsules, "acme");
    auto partial_write =
        [n = 0]() mutable -> cnetmod::task<std::expected<std::span<const std::byte>, error_code>> {
        if (n++ == 0)
            co_return std::as_bytes(std::span{"part", 4});
        co_return std::unexpected{error_code::upstream_unavailable};
    };
    const auto interrupted_write = cnetmod::sync_wait(
        storage->put_stream(*scope, "stream.bin", partial_write, 32, "application/octet-stream"));
    const auto limited = cnetmod::sync_wait(
        storage->put_stream(*scope, "stream.bin", partial_write, 3, "application/octet-stream"));
    bool staged = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(temp_root))
        if (entry.path().extension() == ".tmp")
            staged = true;
    expect.check(
        !interrupted_write && interrupted_write.error() == error_code::upstream_unavailable && !limited &&
            limited.error() == error_code::request_invalid_argument && !staged &&
            get_streamed().body == "onetwo",
        "mid-write error and byte limit discard staging data without replacing the file");

    const auto cross_tenant =
        client.request("GET", "/api/v1/files?key=avatars/logo.bin", {}, {{"X-Tenant-ID", "beta"}});
    expect.check(cross_tenant.status == 404, "GET /api/v1/files enforces strict cross-tenant isolation");

    const auto traversal =
        client.request("PUT", "/api/v1/files?key=../../etc/passwd", "evil", {{"X-Tenant-ID", "acme"}});
    expect.check(
        traversal.status == 400 || traversal.status == 403,
        "PUT /api/v1/files blocks path traversal attacks via path_guard");

    const auto deleted =
        client.request("DELETE", "/api/v1/files?key=avatars/logo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(
        deleted.status == 200 && deleted.body.contains("\"deleted\":true"),
        "DELETE /api/v1/files removes stored object");

    const auto after_delete =
        client.request("GET", "/api/v1/files?key=avatars/logo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(after_delete.status == 404, "GET /api/v1/files returns 404 after deletion");

    // Multipart upload (out-of-order + part overwrite/resume + streaming merge)
    const auto init_resp = client.post_json(
        "/api/v1/files/multipart/init",
        cnetmod::json::object({
            {"key", "videos/demo.bin"},
            {"contentType", "application/octet-stream"},
        }),
        {{"X-Tenant-ID", "acme"}});
    const auto init_doc = init_resp.json();
    const std::string upload_id = (init_doc && init_doc->contains("uploadId"))
        ? (*init_doc)["uploadId"].get<std::string>()
        : std::string{};
    expect.check(
        init_resp.status == 201 && upload_id.size() == 32U,
        "POST /api/v1/files/multipart/init issues 32-char uploadId");

    // Upload part 2 first, then part 1, then overwrite part 2 (resumable retry)
    const std::string part1(70000U, 'A');
    const std::string part2_old(100U, 'X');
    const std::string part2_final(70000U, 'B');
    const auto up2_old = client.request(
        "PUT",
        std::format("/api/v1/files/multipart/{}/parts/2", upload_id),
        part2_old,
        {{"X-Tenant-ID", "acme"}});
    const auto up1 = client.request(
        "PUT",
        std::format("/api/v1/files/multipart/{}/parts/1", upload_id),
        part1,
        {{"X-Tenant-ID", "acme"}});
    const auto up2_new = client.request(
        "PUT",
        std::format("/api/v1/files/multipart/{}/parts/2", upload_id),
        part2_final,
        {{"X-Tenant-ID", "acme"}});
    expect.check(
        up2_old.status == 200 && up1.status == 200 && up2_new.status == 200 &&
            up2_new.body.contains("\"etag\":"),
        "PUT multipart parts supports out-of-order upload and idempotent part overwrite");

    // Cross-tenant upload_id isolation
    const auto wrong_tenant_part = client.request(
        "PUT",
        std::format("/api/v1/files/multipart/{}/parts/3", upload_id),
        "stolen",
        {{"X-Tenant-ID", "beta"}});
    expect.check(
        wrong_tenant_part.status == 404,
        "multipart part upload enforces strict tenant isolation on uploadId");

    const auto completed = client.post_json(
        std::format("/api/v1/files/multipart/{}/complete", upload_id),
        cnetmod::json::object({}),
        {{"X-Tenant-ID", "acme"}});
    expect.check(
        completed.status == 201 && completed.body.contains("\"sizeBytes\":140000"),
        "POST multipart complete stream-merges parts in order into final object");

    // HEAD metadata & Accept-Ranges check
    const auto head_resp =
        client.request("HEAD", "/api/v1/files?key=videos/demo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(
        head_resp.status == 200 && head_resp.header("Accept-Ranges") == "bytes" &&
            head_resp.header("Content-Length") == "140000" && head_resp.body.empty(),
        "HEAD /api/v1/files reports Accept-Ranges and exact Content-Length");

    // Streaming Range download crossing part boundary (bytes 69995..70004 => "AAAAABBBBB")
    const auto range_resp = client.request(
        "GET",
        "/api/v1/files?key=videos/demo.bin",
        {},
        {{"X-Tenant-ID", "acme"}, {"Range", "bytes=69995-70004"}});
    expect.check(
        range_resp.status == 206 && range_resp.header("Content-Range") == "bytes 69995-70004/140000" &&
            range_resp.body == "AAAAABBBBB",
        "GET /api/v1/files with Range returns 206 Partial Content across merged boundary");

    const auto open_range = client.request(
        "GET",
        "/api/v1/files?key=videos/demo.bin",
        {},
        {{"X-Tenant-ID", "acme"}, {"Range", "bytes=139996-"}});
    expect.check(
        open_range.status == 206 && open_range.body == "BBBB" && open_range.header("Content-Length") == "4",
        "open-ended download reads to the last byte");
    const auto multi_range = client.request(
        "GET",
        "/api/v1/files?key=videos/demo.bin",
        {},
        {{"X-Tenant-ID", "acme"}, {"Range", "bytes=0-1,4-5"}});
    expect.check(
        multi_range.status == 416 && multi_range.header("Content-Range") == "bytes */140000",
        "unsupported multiple ranges return the resource length");

    // Suffix Range download (last 4 bytes => "BBBB")
    const auto suffix_resp = client.request(
        "GET",
        "/api/v1/files?key=videos/demo.bin",
        {},
        {{"X-Tenant-ID", "acme"}, {"Range", "bytes=-4"}});
    expect.check(
        suffix_resp.status == 206 && suffix_resp.header("Content-Range") == "bytes 139996-139999/140000" &&
            suffix_resp.body == "BBBB",
        "GET /api/v1/files supports RFC 9110 suffix byte ranges");

    // Out-of-bounds Range => 416
    const auto invalid_range = client.request(
        "GET",
        "/api/v1/files?key=videos/demo.bin",
        {},
        {{"X-Tenant-ID", "acme"}, {"Range", "bytes=999999-1000000"}});
    expect.check(
        invalid_range.status == 416 && invalid_range.header("Content-Range") == "bytes */140000",
        "GET /api/v1/files rejects out-of-bounds Range with 416");

    // Full streaming download (> 64 KiB chunk size => multi-chunk pull through response_body_source)
    const auto full_stream =
        client.request("GET", "/api/v1/files?key=videos/demo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(
        full_stream.status == 200 && full_stream.body.size() == 140000U &&
            full_stream.body.substr(0, 70000U) == part1 && full_stream.body.substr(70000U) == part2_final,
        "GET /api/v1/files streams multi-chunk payload (>64KiB) losslessly via response_body_source");

    // Abort multipart cleans up temporary parts
    const auto abort_init = client.post_json(
        "/api/v1/files/multipart/init",
        cnetmod::json::object({{"key", "videos/aborted.bin"}}),
        {{"X-Tenant-ID", "acme"}});
    const auto abort_doc = abort_init.json();
    const std::string abort_id = (abort_doc && abort_doc->contains("uploadId"))
        ? (*abort_doc)["uploadId"].get<std::string>()
        : std::string{};
    const auto aborted = client.request(
        "DELETE",
        std::format("/api/v1/files/multipart/{}", abort_id),
        {},
        {{"X-Tenant-ID", "acme"}});
    expect.check(
        aborted.status == 200 && aborted.body.contains("\"aborted\":true"),
        "DELETE /api/v1/files/multipart/:uploadId aborts and purges staging parts");

    // Orphan multipart GC purges stale staging uploads without touching committed files
    const auto orphan_init = client.post_json(
        "/api/v1/files/multipart/init",
        cnetmod::json::object({{"key", "videos/orphan.bin"}}),
        {{"X-Tenant-ID", "acme"}});
    const auto orphan_doc = orphan_init.json();
    const std::string orphan_id = (orphan_doc && orphan_doc->contains("uploadId"))
        ? (*orphan_doc)["uploadId"].get<std::string>()
        : std::string{};
    expect.check(
        orphan_init.status == 201 && !orphan_id.empty(),
        "orphan multipart upload created for GC test");
    const auto purged = cnetmod::sync_wait(storage->purge_expired_multiparts(std::chrono::seconds{0}));
    expect.check(
        purged.has_value() && *purged == 1U,
        "purge_expired_multiparts removes stale orphan staging uploads");
    const auto still_present =
        client.request("HEAD", "/api/v1/files?key=videos/demo.bin", {}, {{"X-Tenant-ID", "acme"}});
    expect.check(
        still_present.status == 200,
        "purge_expired_multiparts leaves committed objects untouched");

    std::filesystem::remove_all(temp_root, ec);
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_secret_vault(expect);
    check_realtime_hub_and_cluster_fanout(expect);
    check_control_routes_and_openapi(expect);
    check_local_file_upload_download(expect);
    return expect.report();
}
