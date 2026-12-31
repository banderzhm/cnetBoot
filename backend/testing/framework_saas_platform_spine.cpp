import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.web.validation;
import cnetboot.framework.web.openapi;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace tenant_mod = cnetboot::tenant;
namespace storage = cnetboot::framework::storage;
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
        std::println("framework_saas_platform_spine: {} checks, {} failures", total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

class mock_participant final : public saas::tenant_lifecycle_participant
{
public:
    mock_participant(std::string mod, std::vector<std::string>& log)
        : module_{std::move(mod)},
          log_{&log}
    {}

    auto name() const noexcept -> std::string_view override
    {
        return module_;
    }

    auto on_provision(const saas::tenant_scope& scope)
        -> cnetmod::task<std::expected<void, error_code>> override
    {
        log_->push_back(std::format("provision:{}:{}", module_, scope.tenant_id()));
        co_return {};
    }

    auto on_export(const saas::tenant_scope& scope)
        -> cnetmod::async_generator<saas::export_record> override
    {
        co_yield saas::export_record{
            .module_name = module_,
            .entity_type = "item",
            .record_id = std::format("{}-1", scope.tenant_id()),
            .json_payload = R"({"ok":true})",
        };
    }

    auto on_purge(const saas::tenant_scope& scope)
        -> cnetmod::task<std::expected<void, error_code>> override
    {
        log_->push_back(std::format("purge:{}:{}", module_, scope.tenant_id()));
        co_return {};
    }

private:
    std::string module_;
    std::vector<std::string>* log_;
};

void check_access_scope_and_workspaces(checklist& expect)
{
    saas::tenant_capsule_store capsules;
    capsules.put({.tenant_id = "acme", .plan = "enterprise"});
    capsules.put({.tenant_id = "globex", .plan = "pro"});

    saas::workspace_directory dir;
    cnetmod::sync_wait(dir.upsert_membership({
        .user_id = 7,
        .tenant_id = "acme",
        .role = "manager",
        .dept_id = 10,
        .allowed_dept_ids = {10, 11, 12},
        .data_scope = saas::data_scope_kind::dept_tree,
    }));
    cnetmod::sync_wait(dir.upsert_membership({
        .user_id = 7,
        .tenant_id = "globex",
        .role = "member",
        .dept_id = 20,
        .data_scope = saas::data_scope_kind::self_only,
    }));
    cnetmod::sync_wait(dir.link_oidc(
        7,
        {.provider = "feishu", .subject = "ou_123", .email = "alice@acme.io", .email_verified = true}));

    expect.check(
        cnetmod::sync_wait(dir.find_user_by_oidc("feishu", "ou_123")) == 7 &&
            cnetmod::sync_wait(dir.list_user_workspaces(7)).size() == 2,
        "SSO identity maps to multi-workspace user");

    const auto acme_access = cnetmod::sync_wait(dir.resolve_access(capsules, 7, "acme"));
    expect.check(
        acme_access.has_value() && acme_access->can_access_row(99, 11) &&
            !acme_access->can_access_row(99, 30) && acme_access->row_filter().dept_ids.size() == 3,
        "dept_tree data scope permits child departments and blocks external departments");

    const auto globex_access = cnetmod::sync_wait(dir.resolve_access(capsules, 7, "globex"));
    expect.check(
        globex_access.has_value() && globex_access->can_access_row(7, 20) &&
            !globex_access->can_access_row(8, 20),
        "self_only data scope restricts access to own rows");

    const auto acme_scope = *saas::tenant_scope_issuer::issue_from_store(capsules, "acme");
    const auto invite = cnetmod::sync_wait(
        dir.create_invite(acme_scope, "bob@acme.io", "editor", 11, 60'000, 1000));
    const auto accepted = cnetmod::sync_wait(dir.accept_invite(invite.token, 8, 2000));
    expect.check(
        accepted.has_value() && accepted->tenant_id == "acme" && accepted->role == "editor",
        "workspace invite onboards new member cleanly");
    expect.check(
        !cnetmod::sync_wait(dir.accept_invite(invite.token, 9, 2000)).has_value(),
        "used workspace invite cannot be replayed");

    auto single = cnetmod::sync_wait(
        dir.create_invite(acme_scope, "one@acme.io", "editor", 11, 10000, 1000));
    std::atomic_int winners{};
    std::barrier ready{4};
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back([&, i] {
                ready.arrive_and_wait();
                if (cnetmod::sync_wait(dir.accept_invite(single.token, 20 + i, 2000)))
                    ++winners;
            });
    }
    expect.check(winners == 1, "only one concurrent invite acceptance can publish a membership");
}

void check_lifecycle_event_spine_and_jobs(checklist& expect)
{
    const auto root = std::filesystem::temp_directory_path() / "cnetboot_saas_spine_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    saas::tenant_capsule_store capsules;
    capsules.put({.tenant_id = "acme", .plan = "enterprise"});
    capsules.put({.tenant_id = "globex", .plan = "pro"});
    const auto acme = *saas::tenant_scope_issuer::issue_from_store(capsules, "acme");
    const auto globex = *saas::tenant_scope_issuer::issue_from_store(capsules, "globex");

    // 1. Inverted tenant lifecycle: provision -> streaming export -> reverse-order purge.
    std::vector<std::string> lifecycle_log;
    saas::tenant_lifecycle_coordinator lifecycle;
    lifecycle.register_participant(std::make_shared<mock_participant>("crm", lifecycle_log));
    lifecycle.register_participant(std::make_shared<mock_participant>("billing", lifecycle_log));

    expect.check(
        cnetmod::sync_wait(lifecycle.provision(acme)).has_value() &&
            lifecycle_log == std::vector<std::string>{"provision:crm:acme", "provision:billing:acme"},
        "lifecycle provisions registered business participants in order");

    storage::local_object_storage store{root};
    const auto exported = cnetmod::sync_wait(
        lifecycle.export_to_storage(acme, store, "exports/full.ndjson"));
    expect.check(
        exported.has_value() && exported->record_count == 2 && exported->artifact.size_bytes > 0,
        "streaming export writes all participants' NDJSON into tenant object storage");

    lifecycle_log.clear();
    expect.check(
        cnetmod::sync_wait(lifecycle.purge(acme)).has_value() &&
            lifecycle_log == std::vector<std::string>{"purge:billing:acme", "purge:crm:acme"},
        "lifecycle purges participants in reverse registration order");

    // 2. Unified event spine fanning out to Audit Diff + Signed Webhook + Realtime + failing reactor.
    std::vector<std::string> audit_diffs;
    std::vector<tenant_mod::webhook_delivery> webhooks;
    tenant_mod::webhook_dispatcher wh_dispatcher{
        [&webhooks](const tenant_mod::webhook_delivery& d) -> cnetmod::task<bool> {
            webhooks.push_back(d);
            co_return true;
        }
    };
    cnetmod::sync_wait(wh_dispatcher.register_subscription(
        acme,
        {
            .subscription_id = "sub-orders",
            .endpoint_url = "https://acme.example/orders",
            .signing_secret = "whsec_orders",
            .events = {"order.created"},
        }));

    saas::event_spine spine;
    spine.add_reactor({
        .name = "audit_diff",
        .topic_pattern = "*",
        .handler = [&audit_diffs](const saas::tenant_event& ev) -> cnetmod::task<bool> {
            audit_diffs.push_back(ev.before_json + "->" + ev.after_json);
            co_return true;
        },
    });
    spine.add_reactor(tenant_mod::make_webhook_reactor(wh_dispatcher, capsules, "order.*"));
    spine.add_reactor({
        .name = "flaky_email",
        .topic_pattern = "order.created",
        .handler = [](const saas::tenant_event&) -> cnetmod::task<bool> { co_return false; },
    });

    const auto report = cnetmod::sync_wait(spine.publish(
        acme,
        {
            .event_type = "order.created",
            .aggregate_type = "order",
            .aggregate_id = "ord-42",
            .actor_id = "user-7",
            .payload_json = R"({"id":"ord-42","total":199})",
            .before_json = "null",
            .after_json = R"({"status":"paid"})",
        }));
    expect.check(
        report.matched_reactors == 3 && report.succeeded == 2 &&
            report.failed_reactors == std::vector<std::string>{"flaky_email"} && audit_diffs.size() == 1 &&
            webhooks.size() == 1,
        "event spine fans out to audit diff and signed webhooks while isolating reactor failure");

    // 3. Async batch job runner with tenant isolation and graceful drain rejection.
    saas::drain_tracker drain;
    saas::async_job_runner jobs{&drain};
    const auto completed_job = cnetmod::sync_wait(jobs.run(
        acme,
        "csv_export",
        [](const saas::job_context& ctx) -> cnetmod::task<std::expected<std::string, std::string>> {
            ctx.report_progress(50);
            co_return std::string{"exports/orders.csv"};
        }));
    expect.check(
        completed_job.has_value() && completed_job->status == saas::job_status::completed &&
            completed_job->progress_percent == 100 &&
            completed_job->result_object_key == "exports/orders.csv",
        "async job runner tracks completion and artifact key");
    expect.check(
        !cnetmod::sync_wait(jobs.find(globex, completed_job->job_id)).has_value(),
        "other tenant cannot inspect acme's async job");

    drain.begin_drain();
    const auto rejected_job = cnetmod::sync_wait(jobs.run(
        acme,
        "csv_export",
        [](const saas::job_context&) -> cnetmod::task<std::expected<std::string, std::string>> {
            co_return std::string{};
        }));
    expect.check(
        !rejected_job && rejected_job.error() == error_code::upstream_unavailable,
        "async job runner rejects new work once graceful drain begins");

    std::filesystem::remove_all(root, ec);
}

void check_validation_and_openapi(checklist& expect)
{
    web::validator v;
    v.required("name", "  ")
        .email("email", "not-an-email")
        .range("pageSize", std::int64_t{500}, 1, 100)
        .one_of("plan", "ultra", {"free", "pro", "enterprise"});
    const auto res = v.finish();
    expect.check(
        !res && res.error().errors().size() == 4,
        "declarative validator collects all field violations");
    const auto err_json = cnetmod::json::write_document(res.error().to_document()).value_or("");
    expect.check(
        err_json.contains("\"field\":\"email\"") && err_json.contains("\"rule\":\"one_of\""),
        "validation result serializes structured field errors");

    web::openapi_builder spec({.title = "cnetBoot SaaS", .version = "2.0.0"});
    spec.add_operation({
        .method = "POST",
        .path = "/api/v1/orders",
        .summary = "Create order",
        .operation_id = "createOrder",
        .tags = {"orders"},
        .permission = "order:create",
        .success_status = 201,
    });
    const auto spec_json = cnetmod::json::write_document(spec.build_document()).value_or("");
    expect.check(
        spec_json.contains("\"openapi\":\"3.1.0\"") && spec_json.contains("\"/api/v1/orders\"") &&
            spec_json.contains("\"apiKeyAuth\"") && spec_json.contains("\"x-permission\":\"order:create\""),
        "OpenAPI 3.1 builder exports paths, permissions, and security schemes");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_access_scope_and_workspaces(expect);
    check_lifecycle_event_spine_and_jobs(expect);
    check_validation_and_openapi(expect);
    return expect.report();
}
