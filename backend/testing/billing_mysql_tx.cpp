import std;
import cnetboot.tenant.service.workspace_service;
import cnetmod.core.net_init;
import cnetmod.application;
import cnetmod.application.mysql_orm;
import cnetmod.coro;
import cnetmod.io;
import cnetmod.protocol.mysql;
import cnetboot.framework.error;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.record;
import cnetboot.framework.feature_flags.mysql;
import cnetmod.orm;
import cnetboot.framework.db.mysql_statements;
import cnetmod.protocol.http;
import cnetboot.framework.security.authorization;
import cnetboot.framework.security.permission_sync;
import cnetboot.framework.migration;
import cnetboot.framework.migration.mysql;
import cnetboot.framework.outbox;
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.mapper.billing_mapper;
import cnetboot.tenant.mapper.tenant_mapper;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.tenant_hydrator;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;

namespace {

namespace app = cnetmod::application;
namespace billing = cnetboot::billing;
namespace saas = cnetboot::framework::saas;
using error_code = cnetboot::framework::error::error_code;

constexpr int k_skipped = 77;

auto env_or(const char* primary, const char* secondary, std::string fallback) -> std::string
{
    if (const char* v = std::getenv(primary); v != nullptr && *v != '\0')
        return std::string{v};
    if (secondary != nullptr)
    {
        if (const char* v = std::getenv(secondary); v != nullptr && *v != '\0')
            return std::string{v};
    }
    return fallback;
}

class assertions
{
public:
    void check(bool condition, std::string_view what)
    {
        ++total_;
        if (!condition)
        {
            ++failed_;
            std::println("FAIL: {}", what);
        }
    }

    [[nodiscard]] auto report(std::string_view suite) const -> int
    {
        std::println("{}: {} checks, {} failures", suite, total_, failed_);
        return failed_ == 0 ? 0 : 1;
    }

private:
    int total_{0};
    int failed_{0};
};

class live_mock_rail final : public billing::payment_rail
{
public:
    int checkouts{};
    int refunds{};
    auto name() const noexcept -> std::string_view override
    {
        return "live_mock";
    }

    auto create_checkout(const billing::checkout_request& cmd)
        -> cnetmod::task<std::expected<billing::checkout_session, std::string>> override
    {
        ++checkouts;
        co_return billing::checkout_session{
            .rail_name = "live_mock",
            .external_payment_id = "ext_" + cmd.invoice_id,
            .checkout_url = "https://pay.example.test/" + cmd.invoice_id,
        };
    }

    auto verify_and_parse_webhook(const billing::header_table&, std::string_view, std::int64_t) const
        -> std::expected<billing::payment_fact, error_code> override
    {
        return std::unexpected{error_code::request_invalid_argument};
    }

    auto query_status(std::string_view, std::string_view)
        -> cnetmod::task<std::expected<std::optional<billing::payment_fact>, std::string>> override
    {
        co_return std::optional<billing::payment_fact>{std::nullopt};
    }

    auto create_refund(const billing::refund_command& cmd)
        -> cnetmod::task<std::expected<billing::refund_receipt, std::string>> override
    {
        ++refunds;
        if (cmd.idempotency_key == "unknown-refund")
            co_return std::unexpected{std::string{"reply lost"}};
        co_return billing::refund_receipt{
            .external_refund_id = "ext_ref_" + cmd.refund_id,
            .settled_immediately = true,
        };
    }
};

auto execute_sql_file(cnetmod::mysql::client& conn, const std::filesystem::path& path)
    -> cnetmod::task<std::expected<void, std::string>>
{
    std::ifstream ifs{path};
    if (!ifs)
        co_return std::unexpected{"failed to open migration: " + path.string()};

    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string content = ss.str();

    std::string stmt;
    std::istringstream lines{content};
    std::string line;
    while (std::getline(lines, line))
    {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            continue;
        if (line.substr(first, 2) == "--")
            continue;
        stmt += line;
        stmt.push_back('\n');
        if (line.find(';') != std::string::npos)
        {
            const auto res = co_await conn.execute(stmt);
            if (!res.ok())
                co_return std::unexpected{res.error_msg + " while running: " + stmt};
            stmt.clear();
        }
    }
    co_return {};
}

template <typename T>
auto make_repo(app::mysql_service& mysql) -> app::managed_repository<T>
{
    auto handle = app::make_mysql_repository_handle<T>(mysql);
    if (!handle)
        throw std::runtime_error("failed to create mysql repository handle");
    return app::managed_repository<T>{std::move(*handle)};
}

auto count_rows(cnetmod::mysql::client& conn, std::string_view sql) -> cnetmod::task<std::int64_t>
{
    const auto res = co_await conn.execute(sql);
    if (!res.ok() || res.rows.empty() || res.rows[0].empty())
        co_return -1;
    co_return res.rows[0][0].get_int64();
}

} // namespace

auto main(int argc, char** argv) -> int
{
    cnetmod::net_init network;
    const auto host = env_or("CNETBOOT_MYSQL_HOST", "CNETBOOT_TEST_MYSQL_HOST", "127.0.0.1");
    const auto port = static_cast<std::uint16_t>(
        std::stoi(env_or("CNETBOOT_MYSQL_PORT", "CNETBOOT_TEST_MYSQL_PORT", "3306")));
    const auto user = env_or("CNETBOOT_MYSQL_USER", "CNETBOOT_TEST_MYSQL_USER", "root");
    const auto pass = env_or("CNETBOOT_MYSQL_PASSWORD", "CNETBOOT_TEST_MYSQL_PASSWORD", "cnetboot");
    const auto db = env_or("CNETBOOT_MYSQL_DB", "CNETBOOT_TEST_MYSQL_DB", "cnetboot_test");
    const std::filesystem::path migrations_dir = argc > 1 ? std::filesystem::path{argv[1]}
                                                          : std::filesystem::path{"migrations"};

    auto io_ptr = cnetmod::make_io_context();
    auto& io = *io_ptr;
    cnetmod::mysql::pool_params params{
        .host = host,
        .port = port,
        .username = user,
        .password = pass,
        .database = db,
        .initial_size = 1,
        .max_size = 6,
        .connect_timeout = std::chrono::milliseconds{800},
        .pool_timeout = std::chrono::milliseconds{1500},
        .retry_interval = std::chrono::milliseconds{200},
    };

    app::mysql_service
        mysql{io, std::move(params), "primary", app::service_requirement::required, app::recovery_policy{}};

    assertions expect;
    int exit_code = 0;

    auto driver = [&]() -> cnetmod::task<void> {
        auto& pool = mysql.pool();
        bool pool_done = false;
        auto pool_runner = [&]() -> cnetmod::task<void> {
            co_await pool.async_run();
            pool_done = true;
        };
        cnetmod::spawn(io, pool_runner());

        // Probe MySQL connectivity with a strict 1.5s deadline; skip cleanly (77) when unavailable.
        cnetmod::cancel_token probe_cancel;
        bool probe_finished = false;
        auto probe_watchdog = [&]() -> cnetmod::task<void> {
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{1500});
            if (!probe_finished)
                probe_cancel.cancel();
        };
        cnetmod::spawn(io, probe_watchdog());
        auto probe_conn = co_await mysql.acquire(probe_cancel);
        probe_finished = true;
        if (!probe_conn)
        {
            std::println(
                "cnetboot_billing_mysql_tx: SKIPPED (MySQL {}:{} unavailable: {})",
                host,
                port,
                probe_conn.error().message());
            exit_code = k_skipped;
            co_await pool.cancel();
            io.stop();
            co_return;
        }

        // Apply the real settlement and checkout migrations verbatim.
        for (const char* file :
            {"V001__system_schema.sql",
                "V007__outbox_and_feature_flags.sql",
                "V008__saas_core.sql",
                "V009__billing_and_payments.sql",
                "V013__billing_checkout_attempt.sql",
                "V014__outbox_delivery.sql"})
        {
            const auto ok = co_await execute_sql_file(probe_conn->get(), migrations_dir / file);
            expect.check(ok.has_value(), std::string{"apply migration "} + file);
            if (!ok)
                std::println("migration error: {}", ok.error());
        }

        {
            cnetboot::framework::db::mysql_statements probe{
                R"(<mapper namespace="Probe"><select id="checkNull">SELECT #{value} IS NULL AS is_null</select></mapper>)"
            };
            auto missing = co_await probe.execute(probe_conn->get(), "Probe.checkNull");
            cnetmod::orm::param_context params;
            params.set("value", cnetmod::orm::param_value::null());
            auto bound = co_await probe.execute(probe_conn->get(), "Probe.checkNull", std::move(params));
            expect.check(
                !missing.ok() && missing.error_msg.contains("Probe.checkNull") &&
                    missing.error_msg.contains("value") && bound.ok() && bound.rows.size() == 1,
                "distinguish a missing binding from explicit NULL");
        }
        {
            namespace mg = cnetboot::framework::migration;
            mg::mysql_migration_executor first{mysql}, second{mysql};
            constexpr auto name = "cnetboot_tx_it_lock";
            auto held = co_await first.acquire_lock(name, 1);
            auto busy = co_await second.acquire_lock(name, 0);
            auto ready = co_await first.ensure_history_table();
            const auto version = -std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                                      .count();
            mg::migration_script script{
                .version = version,
                .description = "mapper probe",
                .checksum = "test"
            };
            std::vector<std::string> statements{"SELECT 1"};
            auto recorded = co_await first.apply_script(script, statements);
            auto history = co_await first.load_applied();
            if (recorded)
            {
                auto cleanup =
                    co_await (*probe_conn)
                        ->execute(std::format("DELETE FROM schema_migrations WHERE version = {}", version));
                expect.check(cleanup.ok(), "clean migration probe");
            }
            co_await first.release_lock(name);
            auto takeover = co_await second.acquire_lock(name, 1);
            co_await second.release_lock(name);
            auto free_lock = co_await count_rows(
                probe_conn->get(),
                "SELECT IS_FREE_LOCK('cnetboot_tx_it_lock')");
            expect.check(
                held && !busy && takeover && free_lock == 1,
                "migration lock ownership and release");
            expect.check(
                ready && recorded && history &&
                    std::ranges::any_of(
                        *history,
                        [&](const auto& row) {
                            return row.version == version && row.description == script.description &&
                                row.checksum == script.checksum;
                        }),
                "migration history round trip");
        }
        {
            namespace sec = cnetboot::security;
            auto has_column = co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM information_schema.columns WHERE table_schema = DATABASE() "
                "AND table_name = 'sys_menu' AND column_name = 'route_permission'");
            if (has_column == 0)
            {
                auto upgraded = co_await execute_sql_file(
                    probe_conn->get(),
                    migrations_dir / "V011__route_permission_sync.sql");
                expect.check(upgraded.has_value(), "apply permission migration");
            }
            cnetmod::http::router routes;
            routes.get(
                "/probe",
                [](cnetmod::http::request_context&) -> cnetmod::task<void> { co_return; },
                sec::requires_permission("tx_it:mapper:probe"));
            auto first = co_await sec::sync_mysql_permissions(routes, mysql);
            auto again = co_await sec::sync_mysql_permissions(routes, mysql);
            auto count = co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM sys_menu WHERE route_permission='tx_it:mapper:probe'");
            auto cleanup = co_await (*probe_conn)
                               ->execute(
                                   "DELETE FROM sys_menu WHERE route_permission='tx_it:mapper:probe'");
            expect.check(
                has_column >= 0 && first && again && count == 1 && cleanup.ok(),
                "repeat permission sync");
        }

        namespace ff = cnetboot::framework::feature_flags;
        ff::feature_flag_service flags;
        ff::mysql_feature_flag_loader loader{make_repo<ff::feature_flag_record>(mysql), flags};
        const auto flag_key = std::format(
            "test.flags.{}",
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto seeded = co_await (*probe_conn)
                                ->execute(
                                    std::format(
                                        "INSERT INTO sys_feature_flag (flag_key, enabled, "
                                        "rollout_percentage, tenant_allowlist, user_allowlist) "
                                        "VALUES ('{}', 1, 0, ' org_a , org_b ', ' user_a , user_b ')",
                                        flag_key));
        auto loaded = co_await loader.sync_once();
        expect.check(
            seeded.ok() && loaded && *loaded > 0 && flags.is_enabled(flag_key, {.tenant_id = "org_b"}) &&
                flags.is_enabled(flag_key, {.user_id = "user_a"}) &&
                !flags.is_enabled(flag_key, {.tenant_id = "other"}),
            "feature flags load typed columns and trimmed allowlists");
        if (seeded.ok())
        {
            auto removed =
                co_await (*probe_conn)
                    ->execute(std::format("DELETE FROM sys_feature_flag WHERE flag_key = '{}'", flag_key));
            auto refreshed = co_await loader.sync_once();
            expect.check(
                removed.ok() && refreshed && !flags.is_enabled(flag_key, {.tenant_id = "org_b"}),
                "feature flag refresh removes deleted rules");
        }

        // Clean previous test artifacts for our isolated tenant.
        const std::string tid = "tx_it_tenant";
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_payment_fact_dedup WHERE rail_name = 'live_mock'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_refund WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_checkout_attempt WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_invoice WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_subscription WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM billing_ledger_journal WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)
            ->execute("DELETE FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant'");

        {
            namespace ob = cnetboot::framework::outbox;
            auto store = std::make_shared<ob::mysql_outbox_store>(mysql);
            ob::outbox_event ev{
                .tenant_id = tid,
                .aggregate_type = "test",
                .aggregate_id = "1",
                .event_type = "test.overlap",
                .payload_json = "{}",
                .event_key = "probe"
            };
            auto id = co_await store->append(ev);
            auto dup = co_await store->append(ev);
            expect.check(id && dup && *id == *dup, "outbox stable key deduplicates inserts");
            ev.id = id.value();
            auto claim = co_await store->claim(ev, 0, 100);
            ++ev.lease_version;
            auto busy = co_await store->claim(ev, 99, 200);
            auto takeover = co_await store->claim(ev, 101, 201);
            auto newer = ev;
            ++newer.lease_version;
            auto sent = co_await store->mark_dispatched(newer);
            auto stale = co_await store->mark_retry(ev, 1, 105, "late");
            auto due = co_await store->fetch_due(250, 64);
            expect.check(
                claim && *claim && busy && !*busy && takeover && *takeover && sent && !stale && due &&
                    due->empty(),
                "stale relay cannot overwrite a successful delivery");

            ev.event_key = "dead-replay";
            ev.lease_version = 0;
            auto fresh = co_await store->append(ev);
            expect.check(fresh.has_value(), "append replay fixture");
            if (fresh)
            {
                ev.id = *fresh;
                auto got = co_await store->claim(ev, 0, 100);
                ++ev.lease_version;
                auto renewed = co_await store->renew(ev, 5, 150);
                auto dead = co_await store->mark_dead_letter(ev, 2, "fixture");
                auto depth = co_await store->count_by_status(ob::outbox_status::dead_letter);
                auto backlog = co_await store->backlog(200);
                auto replay = co_await store->replay_dead_letter(ev.id, 201);
                auto pending = co_await store->fetch_due(201, 64);
                expect.check(
                    got && *got && renewed && *renewed && dead && depth && *depth > 0 && backlog &&
                        backlog->dead_letters > 0 && replay && *replay && pending &&
                        std::ranges::any_of(
                            *pending,
                            [&](const auto& row) {
                                return row.id == ev.id && row.event_key == ev.event_key &&
                                    row.retry_count == 0 && row.last_error.empty();
                            }),
                    "outbox lease renewal and dead letter replay");
                (void)co_await (*probe_conn)
                    ->execute(std::format("DELETE FROM sys_outbox_event WHERE id = {}", ev.id));
            }
        }

        {
            namespace tenant = cnetboot::tenant;
            auto connect = [&] {
                return tenant::tenant_mapper{
                    make_repo<tenant::saas_api_key_record>(mysql),
                    make_repo<tenant::saas_webhook_record>(mysql),
                    make_repo<tenant::saas_workspace_invite_record>(mysql)
                };
            };
            saas::tenant_capsule_store caps;
            caps.put({.tenant_id = tid, .plan = "pro"});
            const auto scope = *saas::tenant_scope_issuer::issue_from_store(caps, tid);
            auto mapper = std::make_shared<tenant::tenant_mapper>(connect());
            tenant::api_key_service keys{std::make_shared<tenant::api_key_store>(), mapper};
            tenant::workspace_service invites{std::make_shared<saas::workspace_directory>(), mapper};
            auto key = tenant::api_key_store::prepare_issue(scope, "db-test", {"saas:read"});
            auto invitation = saas::workspace_directory::prepare_create_invite(
                scope,
                "test@example.org",
                "member",
                7,
                60000,
                1000);
            auto issued = co_await keys.issue(key);
            auto invited = co_await invites.invite(invitation);
            auto restored = std::make_shared<tenant::api_key_store>();
            auto workspaces = std::make_shared<saas::workspace_directory>();
            auto loaded = co_await tenant::hydrate_tenant_control_plane(
                {.source = std::make_shared<tenant::tenant_mapper>(connect()),
                    .api_keys = restored,
                    .workspaces = workspaces});
            expect.check(
                issued && invited && loaded.warnings.empty() &&
                    (co_await restored->authenticate(key.plaintext)) &&
                    (co_await workspaces->accept_invite(invitation.token, 42, 2000)),
                "fresh stores recover confirmed keys and invitations from MySQL");
            auto revoked = co_await keys.revoke(scope, key.record.key_id);
            restored = std::make_shared<tenant::api_key_store>();
            loaded = co_await tenant::hydrate_tenant_control_plane(
                {.source = std::make_shared<tenant::tenant_mapper>(connect()), .api_keys = restored});
            auto persisted = co_await restored->find_by_id(key.record.key_id);
            expect.check(
                revoked && loaded.warnings.empty() && persisted && persisted->revoked &&
                    !(co_await restored->authenticate(key.plaintext)),
                "revocation survives cold startup");
            (void)co_await (*probe_conn)
                ->execute("DELETE FROM saas_api_key WHERE tenant_id = 'tx_it_tenant'");
            (void)co_await (*probe_conn)
                ->execute("DELETE FROM saas_workspace_invite WHERE tenant_id = 'tx_it_tenant'");

            auto first = connect();
            auto second = connect();
            tenant::saas_webhook_record row{
                .subscription_id = "tx_it_hook",
                .tenant_id = tid,
                .endpoint_url = "https://old.example",
                .encrypted_secret = "sealed"
            };
            auto saved = co_await first.save_webhook(row);
            auto stale = row;
            row.endpoint_url = "https://new.example";
            auto changed = co_await first.patch_webhook(row, true, false, false);
            stale.enabled = 0;
            auto merged = co_await second.patch_webhook(stale, false, false, true);
            expect.check(
                saved && changed && *changed && merged && *merged &&
                    (**merged).endpoint_url == row.endpoint_url && !(**merged).enabled &&
                    (**merged).encrypted_secret == "sealed",
                "two repositories patch disjoint columns from the same old snapshot");
            auto removed = co_await first.remove_webhook(row.subscription_id);
            auto late = co_await second.patch_webhook(stale, true, false, false);
            expect.check(removed && late && !*late, "late PATCH cannot recreate a deleted webhook");
        }

        billing::billing_mapper mapper{
            make_repo<billing::billing_invoice_record>(mysql),
            make_repo<billing::billing_subscription_record>(mysql),
            make_repo<billing::billing_refund_record>(mysql),
            make_repo<billing::billing_journal_record>(mysql),
            make_repo<billing::billing_payment_fact_record>(mysql),
        };

        bool lose_checkout_reply = false;
        auto wire_engine = [&](billing::billing_engine& engine) {
            engine.register_plan(
                billing::plan_definition{
                    .plan_id = "pro_cny",
                    .name = "Pro Monthly",
                    .interval_days = 30,
                    .price = {.minor = 9900, .currency = "CNY"},
                    .included_gas = 0,
                    .capsule_template = {
                        .plan = "pro_cny",
                        .allow_thinking = true,
                        .allow_fast_mode = true,
                        .max_concurrent_streams = 8,
                    },
                });
            engine.set_persistence_sink({
                .commit_checkout = [&mapper, &mysql, &lose_checkout_reply](
                                       const auto& inv,
                                       const auto& sub,
                                       const auto& session)
                    -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> {
                    auto saved = co_await mapper.commit_checkout_tx(mysql, inv, sub, session);
                    if (saved && lose_checkout_reply)
                        co_return std::unexpected{
                            cnetboot::framework::error::error_code::system_commit_unknown
                        };
                    co_return saved;
                },
                .begin_checkout =
                    [&mapper, &mysql](const auto& inv, std::string_view url, bool replay) {
                        return mapper.begin_checkout(mysql, inv, url, replay);
                    },
                .reserve_refund = [&mapper, &mysql](
                                      const auto& ref,
                                      const auto& inv) { return mapper.reserve_refund(mysql, ref, inv); },
                .attach_receipt = [&mapper, &mysql](
                                      const auto& ref) { return mapper.attach_receipt(mysql, ref); },
                .refund_by_key = [&mapper, &mysql](
                                     std::string_view tenant,
                                     std::string_view key) { return mapper.refund_by_key(tenant, key); },
                .commit_atomic =
                    [&mapper, &mysql](const billing::settlement_commit_bundle& b) {
                        return mapper.commit_settlement_tx(mysql, b);
                    },
                .lookup_checkout =
                    [&mapper, &mysql](std::string_view tenant, std::string_view key, std::string_view url) {
                        return mapper.lookup_checkout(mysql, tenant, key, url);
                    },
                .load_invoice = [&mapper](std::string_view id) { return mapper.find_invoice(id); },
                .load_subscription = [&mapper](
                                         std::string_view id) { return mapper.find_subscription(id); },
                .load_refund = [&mapper](std::string_view id) { return mapper.find_refund(id); },
            });
        };

        billing::payment_rail_registry rails;
        auto provider = std::make_shared<live_mock_rail>();
        rails.register_rail(provider);
        saas::tenant_capsule_store capsules;
        saas::event_spine spine;
        namespace outbox = cnetboot::framework::outbox;
        auto store = std::make_shared<outbox::mysql_outbox_store>(mysql);
        spine.add_reactor({
            .name = "outbox-durable-sink",
            .topic_pattern = "*",
            .handler = [store](const saas::tenant_event& ev) -> cnetmod::task<bool> {
                if (ev.outbox_committed)
                    co_return true;
                const auto saved = co_await store->append(
                    outbox::outbox_event{
                        .tenant_id = ev.tenant_id,
                        .aggregate_type = ev.aggregate_type,
                        .aggregate_id = ev.aggregate_id,
                        .event_type = ev.event_type,
                        .payload_json = ev.payload_json,
                        .next_attempt_at_ms = ev.occurred_at_ms,
                    });
                co_return saved.has_value();
            },
        });

        capsules.put(
            saas::tenant_capsule{
                .tenant_id = tid,
                .plan = "free",
                .version = 1,
            });
        const auto scope = *saas::tenant_scope_issuer::issue_from_store(capsules, tid);

        // 1. Real MySQL single-connection atomic settlement commit (all 6 tables).
        billing::billing_engine engine1{rails, &capsules, {}, &spine};
        wire_engine(engine1);

        lose_checkout_reply = true;
        const auto uncertain = co_await engine1.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-co-1",
            "");
        expect.check(
            !uncertain &&
                uncertain.error() == cnetboot::framework::error::error_code::system_commit_unknown,
            "lost reply after a real checkout commit leaves the key unresolved");
        lose_checkout_reply = false;
        const auto co_res = co_await engine1.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-co-1",
            "");
        expect.check(co_res.has_value(), "real MySQL checkout persists open invoice & subscription");
        if (!co_res)
        {
            exit_code = 1;
            io.stop();
            co_return;
        }

        auto duplicate = co_res->invoice;
        auto orphan = co_res->subscription;
        duplicate.invoice_id += "-collision";
        orphan.subscription_id += "-collision";
        duplicate.subscription_id = orphan.subscription_id;
        const auto rejected = co_await mapper.commit_checkout_tx(mysql, duplicate, orphan, co_res->session);
        expect.check(
            !rejected &&
                rejected.error() == cnetboot::framework::error::error_code::request_idempotency_conflict &&
                co_await count_rows(
                    probe_conn->get(),
                    "SELECT COUNT(*) FROM billing_subscription WHERE tenant_id = 'tx_it_tenant'") == 1,
            "duplicate invoice key rolls back the second subscription");

        billing::billing_engine cold{rails, &capsules, {}, &spine};
        wire_engine(cold);
        auto retry = co_await cold.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-co-1",
            "");
        expect.check(
            retry && retry->invoice.invoice_id == co_res->invoice.invoice_id,
            "cold checkout resolves the stored tenant/key before creating a new invoice");

        auto changed_url = co_await cold.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-co-1",
            "https://example.test/changed");
        expect.check(
            !changed_url && retry && retry->invoice.amount.minor == 9900 &&
                retry->invoice.amount.currency == "CNY" &&
                retry->subscription.subscription_id == co_res->subscription.subscription_id &&
                retry->subscription.status == billing::subscription_status::trialing &&
                retry->session.checkout_url == co_res->session.checkout_url && provider->checkouts == 1,
            "reconcile and cold replay use the original session and validate return URL");

        const billing::payment_fact pay_fact{
            .rail_name = "live_mock",
            .provider_event_id = "mysql_evt_pay_1",
            .kind = billing::payment_fact_kind::payment_succeeded,
            .invoice_id = co_res->invoice.invoice_id,
            .external_payment_id = co_res->session.external_payment_id,
            .amount = {.minor = 9900, .currency = "CNY"},
        };
        const auto pay_res = co_await engine1.ingest_fact(pay_fact);
        expect.check(
            pay_res.has_value() && pay_res->applied && !pay_res->deduplicated,
            "real MySQL commit_settlement_tx succeeds across dedup/invoice/sub/journal/capsule/outbox");

        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = "
                "'mysql_evt_pay_1'") == 1,
            "billing_payment_fact_dedup contains committed payment event");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant' AND plan = "
                "'pro_cny' AND created_at > 0 AND updated_at > 0") == 1,
            "saas_tenant_capsule persisted with V008 created_at & updated_at columns");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant' AND event_type = "
                "'billing.invoice.paid' AND next_attempt_at > 0") == 1,
            "sys_outbox_event persisted with V007 table name and next_attempt_at column");

        // 2. Real MySQL rollback verification: force a failure mid-transaction (oversized CHAR(3) currency)
        //    and prove step 1 (billing_payment_fact_dedup) is rolled back cleanly.
        billing::settlement_commit_bundle failing_bundle{
            .fact =
                {
                    .rail_name = "live_mock",
                    .provider_event_id = "mysql_evt_rollback_1",
                    .kind = billing::payment_fact_kind::payment_succeeded,
                    .invoice_id = co_res->invoice.invoice_id,
                },
            .applied = true,
            .journal = billing::journal_entry{
                .journal_id = "jrn-rollback-1",
                .tenant_id = tid,
                .debit_account = "d",
                .credit_account = "c",
                .amount = {.minor = 100, .currency = "TOO_LONG_CURRENCY_CODE"},
                .reference = "rollback-test",
                .created_at_ms = 1,
            },
        };
        const auto rb_res = co_await mapper.commit_settlement_tx(mysql, failing_bundle);
        expect.check(!rb_res.has_value(), "mid-transaction SQL error fails commit_settlement_tx");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = "
                "'mysql_evt_rollback_1'") == 0,
            "MySQL ROLLBACK reverts step 1 billing_payment_fact_dedup cleanly");

        // 3. Simulated process restart: bounded load_snapshot() excludes paid invoices,
        //    yet duplicate webhook dedup AND first refund via cache-aside DB fallback both succeed!
        billing::billing_engine restarted{rails, &capsules, {}, &spine};
        wire_engine(restarted);
        const auto snap = co_await mapper.load_snapshot();
        expect.check(snap.has_value(), "bounded load_snapshot succeeds on live MySQL");
        if (snap)
            co_await restarted.hydrate(*snap);

        expect.check(
            !(co_await restarted.find_invoice(scope, co_res->invoice.invoice_id)).has_value(),
            "paid invoice is intentionally excluded from bounded startup snapshot");

        // 3b. Async queries read the durable invoice and subscription after restart.
        const auto queried_inv = co_await restarted.get_invoice(scope, co_res->invoice.invoice_id);
        expect.check(
            queried_inv.has_value() && queried_inv->status == billing::invoice_status::paid,
            "async get_invoice reads historical paid invoice from MySQL after restart");
        const auto queried_sub = co_await restarted.get_subscription(
            scope,
            co_res->subscription.subscription_id);
        expect.check(
            queried_sub.has_value() && queried_sub->status == billing::subscription_status::active,
            "async get_subscription reads subscription from MySQL after restart");

        const auto dup_after_restart = co_await restarted.ingest_fact(pay_fact);
        expect.check(
            dup_after_restart.has_value() && dup_after_restart->deduplicated && !dup_after_restart->applied,
            "restarted instance deduplicates replayed webhook against real MySQL primary key");

        const auto refund_after_restart = co_await restarted.request_refund(
            scope,
            co_res->invoice.invoice_id,
            9900,
            "post-restart full refund",
            billing::clawback_policy::immediate_downgrade,
            "idem-mysql-ref-1");
        expect.check(
            refund_after_restart.has_value() &&
                refund_after_restart->status == billing::refund_status::succeeded,
            "first refund on paid invoice after restart succeeds via cache-aside DB fallback");

        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_invoice WHERE tenant_id = 'tx_it_tenant' AND status = "
                "'refunded'") == 1,
            "billing_invoice transitioned to refunded in MySQL");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_subscription WHERE tenant_id = 'tx_it_tenant' AND status = "
                "'canceled'") == 1,
            "billing_subscription transitioned to canceled in MySQL");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant' AND plan = "
                "'free'") == 1,
            "saas_tenant_capsule downgraded back to free in MySQL");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant' AND event_type = "
                "'billing.refund.succeeded'") == 1,
            "billing.refund.succeeded appended to sys_outbox_event in MySQL");

        auto original_invoice = co_await engine1.get_invoice(scope, co_res->invoice.invoice_id);
        auto original_sub = co_await engine1.get_subscription(scope, co_res->subscription.subscription_id);
        expect.check(
            original_invoice && original_invoice->status == billing::invoice_status::refunded &&
                original_invoice->refundable_minor() == 0 && original_sub &&
                original_sub->status == billing::subscription_status::canceled,
            "original engine observes another engine's refund and subscription cancellation");
        billing::billing_engine replay_only{rails, &capsules, {}, &spine};
        wire_engine(replay_only);
        auto cold_refund = co_await replay_only.request_refund(
            scope,
            co_res->invoice.invoice_id,
            9900,
            "post-restart full refund",
            billing::clawback_policy::immediate_downgrade,
            "idem-mysql-ref-1");
        expect.check(
            cold_refund && cold_refund->status == billing::refund_status::succeeded &&
                !(co_await replay_only.find_invoice(scope, co_res->invoice.invoice_id)),
            "cold refund replay needs neither invoice nor subscription hydration");
        auto mismatch = co_await restarted.request_refund(
            scope,
            co_res->invoice.invoice_id,
            123,
            "post-restart full refund",
            billing::clawback_policy::immediate_downgrade,
            "idem-mysql-ref-1");
        auto previous = co_await engine1.request_refund(
            scope,
            co_res->invoice.invoice_id,
            9900,
            "post-restart full refund",
            billing::clawback_policy::immediate_downgrade,
            "idem-mysql-ref-1");
        auto stale = co_await engine1.request_refund(
            scope,
            co_res->invoice.invoice_id,
            9900,
            "second node",
            billing::clawback_policy::immediate_downgrade,
            "other-node");
        auto closed = co_await cold.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-co-1",
            "");
        expect.check(
            refund_after_restart && !mismatch &&
                mismatch.error() == error_code::request_idempotency_conflict && previous &&
                previous->refund_id == refund_after_restart->refund_id,
            "durable replay checks refund parameters and returns the original refund");
        expect.check(!closed && provider->checkouts == 1, "closed invoice cannot start another checkout");
        expect.check(
            !stale && provider->refunds == 1 &&
                co_await count_rows(
                    probe_conn->get(),
                    "SELECT COUNT(*) FROM billing_refund WHERE tenant_id='tx_it_tenant' AND "
                    "status='succeeded'") == 1,
            "stale engine cannot issue a second full refund");

        // 4. Multi-instance concurrent settlement test: two independent billing_engine nodes
        //    sharing the same live MySQL race to ingest the exact same payment webhook.
        billing::billing_engine node_a{rails, &capsules, {}, &spine};
        billing::billing_engine node_b{rails, &capsules, {}, &spine};
        wire_engine(node_a);
        wire_engine(node_b);

        const auto multi_co = co_await node_a.create_subscription_checkout(
            scope,
            "pro_cny",
            "live_mock",
            "idem-mysql-multi-co-1",
            "");
        expect.check(multi_co.has_value(), "multi-instance checkout succeeds on node_a");

        const billing::payment_fact multi_fact{
            .rail_name = "live_mock",
            .provider_event_id = "mysql_evt_multi_race_1",
            .kind = billing::payment_fact_kind::payment_succeeded,
            .invoice_id = multi_co->invoice.invoice_id,
            .external_payment_id = multi_co->session.external_payment_id,
            .amount = {.minor = 9900, .currency = "CNY"},
        };

        std::expected<billing::settlement_outcome, error_code> res_a = std::unexpected{
            error_code::upstream_unavailable
        };
        std::expected<billing::settlement_outcome, error_code> res_b = std::unexpected{
            error_code::upstream_unavailable
        };
        int race_done = 0;
        auto run_a = [&]() -> cnetmod::task<void> {
            res_a = co_await node_a.ingest_fact(multi_fact);
            ++race_done;
        };
        auto run_b = [&]() -> cnetmod::task<void> {
            res_b = co_await node_b.ingest_fact(multi_fact);
            ++race_done;
        };
        cnetmod::spawn(io, run_a());
        cnetmod::spawn(io, run_b());
        while (race_done < 2)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});

        const bool exactly_one_applied = res_a.has_value() && res_b.has_value() &&
            ((res_a->applied && res_b->deduplicated) || (res_b->applied && res_a->deduplicated));
        expect.check(
            exactly_one_applied,
            "multi-instance concurrent settlement applies exactly once and deduplicates the racer");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = "
                "'mysql_evt_multi_race_1'") == 1,
            "MySQL dedup primary key records exactly 1 row under dual-instance race");
        expect.check(
            co_await count_rows(
                probe_conn->get(),
                "SELECT COUNT(*) FROM billing_ledger_journal WHERE tenant_id = 'tx_it_tenant' AND "
                "reference = '" +
                    multi_co->invoice.invoice_id + "'") == 1,
            "MySQL ledger journal records exactly 1 credit entry under dual-instance race");

        auto lost = co_await node_a.request_refund(
            scope,
            multi_co->invoice.invoice_id,
            100,
            "unknown",
            billing::clawback_policy::immediate_downgrade,
            "unknown-refund");
        auto replay_lost = co_await node_b.request_refund(
            scope,
            multi_co->invoice.invoice_id,
            100,
            "unknown",
            billing::clawback_policy::immediate_downgrade,
            "unknown-refund");
        expect.check(
            !lost && !replay_lost && lost.error() == error_code::system_commit_unknown &&
                replay_lost.error() == error_code::system_commit_unknown && provider->refunds == 2,
            "a missing receipt never becomes a successful response on retry");
        auto pending = co_await mapper.refund_by_key(tid, "unknown-refund");
        if (pending && *pending)
        {
            billing::payment_fact failed{
                .rail_name = "live_mock",
                .provider_event_id = "refund-rejected",
                .kind = billing::payment_fact_kind::refund_failed,
                .invoice_id = multi_co->invoice.invoice_id,
                .refund_id = (**pending).refund_id
            };
            // Simulate delivery to a node still holding the original open invoice.
            billing::billing_engine observer{rails, &capsules, {}, &spine};
            wire_engine(observer);
            co_await observer.hydrate(billing::billing_snapshot{.invoices = {multi_co->invoice}});
            auto released = co_await observer.ingest_fact(failed);
            auto refreshed = co_await mapper.find_invoice(multi_co->invoice.invoice_id);
            expect.check(
                refreshed && *refreshed && (**refreshed).status == billing::invoice_status::paid &&
                    (**refreshed).captured_minor == 9900 && (**refreshed).pending_refund_minor == 0,
                "remote refund failure releases only the hold and preserves the settled balance");
            auto rejected_retry = co_await node_b.request_refund(
                scope,
                multi_co->invoice.invoice_id,
                100,
                "unknown",
                billing::clawback_policy::immediate_downgrade,
                "unknown-refund");
            expect.check(
                released && released->applied && !rejected_retry &&
                    rejected_retry.error() == error_code::upstream_unavailable,
                "confirmed rejection releases the reservation but preserves failed replay");
        }
        else
            expect.check(false, "missing pending refund");

        int finished = 0;
        int accepted = 0;
        auto race_refund = [&](billing::billing_engine& engine, std::string key) -> cnetmod::task<void> {
            auto result = co_await engine.request_refund(
                scope,
                multi_co->invoice.invoice_id,
                9900,
                "race",
                billing::clawback_policy::immediate_downgrade,
                key);
            if (result)
                ++accepted;
            ++finished;
        };
        cnetmod::spawn(io, race_refund(node_a, "race-A"));
        cnetmod::spawn(io, race_refund(node_b, "race-B"));
        while (finished != 2)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});
        expect.check(
            accepted == 1 && provider->refunds == 3 &&
                co_await count_rows(
                    probe_conn->get(),
                    "SELECT COUNT(*) FROM billing_invoice WHERE tenant_id='tx_it_tenant' "
                    "AND refunded_minor=captured_minor AND pending_refund_minor=0") == 2,
            "two simultaneous full refunds permit one provider call and one settlement");

        int completed_checkouts = 0;
        std::set<std::string> session_ids;
        auto race_checkout = [&](billing::billing_engine& node) -> cnetmod::task<void> {
            auto result = co_await node.create_subscription_checkout(
                scope,
                "pro_cny",
                "live_mock",
                "race-checkout",
                "");
            if (result)
                session_ids.insert(result->invoice.invoice_id);
            ++completed_checkouts;
        };
        const auto before = provider->checkouts;
        cnetmod::spawn(io, race_checkout(node_a));
        cnetmod::spawn(io, race_checkout(node_b));
        while (completed_checkouts != 2)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});
        expect.check(
            session_ids.size() == 1 && provider->checkouts == before + 1,
            "a concurrent checkout claim reaches the payment provider once");

        co_await restarted.trim_cache(0, 0);
        expect.check(
            !(co_await restarted.find_invoice(scope, co_res->invoice.invoice_id)) &&
                (co_await restarted.get_invoice(scope, co_res->invoice.invoice_id)).has_value() &&
                (co_await restarted.ledger_snapshot()).is_balanced("CNY"),
            "settled history reloads after local eviction");
        co_await pool.cancel();
        while (!pool_done)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});
        flags.upsert({.key = flag_key, .enabled = true, .rollout_percentage = 100});
        auto unavailable = co_await loader.sync_once();
        expect.check(
            !unavailable && flags.is_enabled(flag_key),
            "database failure retains the previous feature flag snapshot");
        exit_code = expect.report("cnetboot_billing_mysql_tx");
        io.stop();
    };

    cnetmod::spawn(io, driver());
    io.run();
    return exit_code;
}
