import std;
import cnetmod.application;
import cnetmod.application.mysql_orm;
import cnetmod.coro;
import cnetmod.io;
import cnetmod.protocol.mysql;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.mapper;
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
    auto name() const noexcept -> std::string_view override { return "live_mock"; }

    auto create_checkout(const billing::checkout_request& cmd)
        -> cnetmod::task<std::expected<billing::checkout_session, std::string>> override
    {
        co_return billing::checkout_session{
            .rail_name = "live_mock",
            .external_payment_id = "ext_" + cmd.invoice_id,
            .checkout_url = "https://pay.example.test/" + cmd.invoice_id,
        };
    }

    auto verify_and_parse_webhook(
        const billing::header_table&, std::string_view, std::int64_t) const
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

auto count_rows(cnetmod::mysql::client& conn, std::string_view sql)
    -> cnetmod::task<std::int64_t>
{
    const auto res = co_await conn.execute(sql);
    if (!res.ok() || res.rows.empty() || res.rows[0].empty())
        co_return -1;
    co_return res.rows[0][0].get_int64();
}

} // namespace

auto main(int argc, char** argv) -> int
{
    const auto host = env_or("CNETBOOT_MYSQL_HOST", "CNETBOOT_TEST_MYSQL_HOST", "127.0.0.1");
    const auto port = static_cast<std::uint16_t>(
        std::stoi(env_or("CNETBOOT_MYSQL_PORT", "CNETBOOT_TEST_MYSQL_PORT", "3306")));
    const auto user = env_or("CNETBOOT_MYSQL_USER", "CNETBOOT_TEST_MYSQL_USER", "root");
    const auto pass = env_or("CNETBOOT_MYSQL_PASSWORD", "CNETBOOT_TEST_MYSQL_PASSWORD", "cnetboot");
    const auto db = env_or("CNETBOOT_MYSQL_DB", "CNETBOOT_TEST_MYSQL_DB", "cnetboot_test");
    const std::filesystem::path migrations_dir =
        argc > 1 ? std::filesystem::path{argv[1]} : std::filesystem::path{"migrations"};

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

    app::mysql_service mysql{
        io, std::move(params), "primary",
        app::service_requirement::required, app::recovery_policy{}};

    assertions expect;
    int exit_code = 0;

    auto driver = [&]() -> cnetmod::task<void>
    {
        auto& pool = mysql.pool();
        bool pool_done = false;
        auto pool_runner = [&]() -> cnetmod::task<void>
        {
            co_await pool.async_run();
            pool_done = true;
        };
        cnetmod::spawn(io, pool_runner());

        // Probe MySQL connectivity with a strict 1.5s deadline; skip cleanly (77) when unavailable.
        cnetmod::cancel_token probe_cancel;
        bool probe_finished = false;
        auto probe_watchdog = [&]() -> cnetmod::task<void>
        {
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{1500});
            if (!probe_finished)
                probe_cancel.cancel();
        };
        cnetmod::spawn(io, probe_watchdog());
        auto probe_conn = co_await mysql.acquire(probe_cancel);
        probe_finished = true;
        if (!probe_conn)
        {
            std::println("cnetboot_billing_mysql_tx: SKIPPED (MySQL {}:{} unavailable: {})",
                host, port, probe_conn.error().message());
            exit_code = k_skipped;
            co_await pool.cancel();
            io.stop();
            co_return;
        }

        // Apply real V007 + V008 + V009 migrations verbatim.
        for (const char* file : {
                 "V007__outbox_and_feature_flags.sql",
                 "V008__saas_core.sql",
                 "V009__billing_and_payments.sql"})
        {
            const auto ok = co_await execute_sql_file(probe_conn->get(), migrations_dir / file);
            expect.check(ok.has_value(), std::string{"apply migration "} + file);
            if (!ok)
                std::println("migration error: {}", ok.error());
        }

        // Clean previous test artifacts for our isolated tenant.
        const std::string tid = "tx_it_tenant";
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM billing_payment_fact_dedup WHERE rail_name = 'live_mock'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM billing_refund WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM billing_invoice WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM billing_subscription WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM billing_ledger_journal WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant'");
        (void)co_await (*probe_conn)->execute(
            "DELETE FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant'");

        billing::billing_mapper mapper{
            make_repo<billing::billing_invoice_record>(mysql),
            make_repo<billing::billing_subscription_record>(mysql),
            make_repo<billing::billing_refund_record>(mysql),
            make_repo<billing::billing_journal_record>(mysql),
            make_repo<billing::billing_payment_fact_record>(mysql),
        };

        auto wire_engine = [&](billing::billing_engine& engine)
        {
            engine.register_plan(billing::plan_definition{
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
                .commit_atomic = [&mapper, &mysql](const billing::settlement_commit_bundle& b) {
                    return mapper.commit_settlement_tx(mysql, b);
                },
                .save_invoice = [&mapper](const billing::invoice_record& inv) {
                    return mapper.save_invoice(inv);
                },
                .save_subscription = [&mapper](const billing::subscription_record& sub) {
                    return mapper.save_subscription(sub);
                },
                .save_refund = [&mapper](const billing::refund_record& ref) {
                    return mapper.save_refund(ref);
                },
                .append_journal = [&mapper](const billing::journal_entry& j) {
                    return mapper.append_journal(j);
                },
                .record_payment_fact = [&mapper](const billing::payment_fact& f) {
                    return mapper.record_payment_fact(f);
                },
                .load_invoice = [&mapper](std::string_view id) {
                    return mapper.find_invoice(id);
                },
                .load_subscription = [&mapper](std::string_view id) {
                    return mapper.find_subscription(id);
                },
                .load_refund = [&mapper](std::string_view id) {
                    return mapper.find_refund(id);
                },
            });
        };

        billing::payment_rail_registry rails;
        rails.register_rail(std::make_shared<live_mock_rail>());
        saas::tenant_capsule_store capsules;
        saas::event_spine spine;

        capsules.put(saas::tenant_capsule{
            .tenant_id = tid,
            .plan = "free",
            .version = 1,
        });
        const auto scope = *saas::tenant_scope_issuer::issue_from_store(capsules, tid);

        // 1. Real MySQL single-connection atomic settlement commit (all 6 tables).
        billing::billing_engine engine1{rails, &capsules, {}, &spine};
        wire_engine(engine1);

        const auto co_res = co_await engine1.create_subscription_checkout(
            scope, "pro_cny", "live_mock", "idem-mysql-co-1", "");
        expect.check(co_res.has_value(), "real MySQL checkout persists open invoice & subscription");

        const billing::payment_fact pay_fact{
            .rail_name = "live_mock",
            .provider_event_id = "mysql_evt_pay_1",
            .kind = billing::payment_fact_kind::payment_succeeded,
            .invoice_id = co_res->invoice.invoice_id,
            .external_payment_id = co_res->session.external_payment_id,
            .amount = {.minor = 9900, .currency = "CNY"},
        };
        const auto pay_res = co_await engine1.ingest_fact(pay_fact);
        expect.check(pay_res.has_value() && pay_res->applied && !pay_res->deduplicated,
            "real MySQL commit_settlement_tx succeeds across dedup/invoice/sub/journal/capsule/outbox");

        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = 'mysql_evt_pay_1'") == 1,
            "billing_payment_fact_dedup contains committed payment event");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant' AND plan = 'pro_cny' AND created_at > 0 AND updated_at > 0") == 1,
            "saas_tenant_capsule persisted with V008 created_at & updated_at columns");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant' AND event_type = 'billing.invoice.paid' AND next_attempt_at > 0") == 1,
            "sys_outbox_event persisted with V007 table name and next_attempt_at column");

        // 2. Real MySQL rollback verification: force a failure mid-transaction (oversized CHAR(3) currency)
        //    and prove step 1 (billing_payment_fact_dedup) is rolled back cleanly.
        billing::settlement_commit_bundle failing_bundle{
            .fact = {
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
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = 'mysql_evt_rollback_1'") == 0,
            "MySQL ROLLBACK reverts step 1 billing_payment_fact_dedup cleanly");

        // 3. Simulated process restart: bounded load_snapshot() excludes paid invoices,
        //    yet duplicate webhook dedup AND first refund via cache-aside DB fallback both succeed!
        billing::billing_engine restarted{rails, &capsules, {}, &spine};
        wire_engine(restarted);
        const auto snap = co_await mapper.load_snapshot();
        expect.check(snap.has_value(), "bounded load_snapshot succeeds on live MySQL");
        if (snap)
            restarted.hydrate(*snap);

        expect.check(!restarted.find_invoice(scope, co_res->invoice.invoice_id).has_value(),
            "paid invoice is intentionally excluded from bounded startup snapshot");

        // 3b. Async cache-aside query (used by GET /api/v1/billing/invoices/:id) transparently
        //     hydrates historical paid invoice & subscription from MySQL after restart!
        const auto queried_inv = co_await restarted.get_invoice(scope, co_res->invoice.invoice_id);
        expect.check(queried_inv.has_value() && queried_inv->status == billing::invoice_status::paid,
            "async get_invoice hydrates historical paid invoice from MySQL after restart");
        const auto queried_sub = co_await restarted.get_subscription(scope, co_res->subscription.subscription_id);
        expect.check(queried_sub.has_value() && queried_sub->status == billing::subscription_status::active,
            "async get_subscription hydrates subscription from MySQL after restart");

        const auto dup_after_restart = co_await restarted.ingest_fact(pay_fact);
        expect.check(dup_after_restart.has_value() && dup_after_restart->deduplicated && !dup_after_restart->applied,
            "restarted instance deduplicates replayed webhook against real MySQL primary key");

        const auto refund_after_restart = co_await restarted.request_refund(
            scope, co_res->invoice.invoice_id, 9900, "post-restart full refund",
            billing::clawback_policy::immediate_downgrade, "idem-mysql-ref-1");
        expect.check(refund_after_restart.has_value() &&
                refund_after_restart->status == billing::refund_status::succeeded,
            "first refund on paid invoice after restart succeeds via cache-aside DB fallback");

        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_invoice WHERE tenant_id = 'tx_it_tenant' AND status = 'refunded'") == 1,
            "billing_invoice transitioned to refunded in MySQL");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_subscription WHERE tenant_id = 'tx_it_tenant' AND status = 'canceled'") == 1,
            "billing_subscription transitioned to canceled in MySQL");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM saas_tenant_capsule WHERE tenant_id = 'tx_it_tenant' AND plan = 'free'") == 1,
            "saas_tenant_capsule downgraded back to free in MySQL");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM sys_outbox_event WHERE tenant_id = 'tx_it_tenant' AND event_type = 'billing.refund.succeeded'") == 1,
            "billing.refund.succeeded appended to sys_outbox_event in MySQL");

        // 4. Multi-instance concurrent settlement test: two independent billing_engine nodes
        //    sharing the same live MySQL race to ingest the exact same payment webhook.
        billing::billing_engine node_a{rails, &capsules, {}, &spine};
        billing::billing_engine node_b{rails, &capsules, {}, &spine};
        wire_engine(node_a);
        wire_engine(node_b);

        const auto multi_co = co_await node_a.create_subscription_checkout(
            scope, "pro_cny", "live_mock", "idem-mysql-multi-co-1", "");
        expect.check(multi_co.has_value(), "multi-instance checkout succeeds on node_a");

        const billing::payment_fact multi_fact{
            .rail_name = "live_mock",
            .provider_event_id = "mysql_evt_multi_race_1",
            .kind = billing::payment_fact_kind::payment_succeeded,
            .invoice_id = multi_co->invoice.invoice_id,
            .external_payment_id = multi_co->session.external_payment_id,
            .amount = {.minor = 9900, .currency = "CNY"},
        };

        std::expected<billing::settlement_outcome, error_code> res_a =
            std::unexpected{error_code::upstream_unavailable};
        std::expected<billing::settlement_outcome, error_code> res_b =
            std::unexpected{error_code::upstream_unavailable};
        int race_done = 0;
        auto run_a = [&]() -> cnetmod::task<void>
        {
            res_a = co_await node_a.ingest_fact(multi_fact);
            ++race_done;
        };
        auto run_b = [&]() -> cnetmod::task<void>
        {
            res_b = co_await node_b.ingest_fact(multi_fact);
            ++race_done;
        };
        cnetmod::spawn(io, run_a());
        cnetmod::spawn(io, run_b());
        while (race_done < 2)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});

        const bool exactly_one_applied =
            res_a.has_value() && res_b.has_value() &&
            ((res_a->applied && res_b->deduplicated) || (res_b->applied && res_a->deduplicated));
        expect.check(exactly_one_applied,
            "multi-instance concurrent settlement applies exactly once and deduplicates the racer");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_payment_fact_dedup WHERE provider_event_id = 'mysql_evt_multi_race_1'") == 1,
            "MySQL dedup primary key records exactly 1 row under dual-instance race");
        expect.check(co_await count_rows(probe_conn->get(),
                "SELECT COUNT(*) FROM billing_ledger_journal WHERE tenant_id = 'tx_it_tenant' AND reference = '" +
                multi_co->invoice.invoice_id + "'") == 1,
            "MySQL ledger journal records exactly 1 credit entry under dual-instance race");

        exit_code = expect.report("cnetboot_billing_mysql_tx");
        co_await pool.cancel();
        while (!pool_done)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{2});
        io.stop();
    };

    cnetmod::spawn(io, driver());
    io.run();
    return exit_code;
}
