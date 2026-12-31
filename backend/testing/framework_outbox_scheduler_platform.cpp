import std;
import cnetmod.coro;
import cnetmod.core.socket;
import cnetmod.io.io_context;
import cnetmod.protocol.http;
import cnetboot.framework.concurrency.distributed_lock;
import cnetboot.framework.feature_flags;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.outbox;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.tenant;
import cnetboot.framework.transaction.unit_of_work;

namespace {

namespace tx = cnetboot::framework::transaction;
namespace ob = cnetboot::framework::outbox;
namespace conc = cnetboot::framework::concurrency;
namespace sched = cnetboot::framework::scheduler;
namespace ten = cnetboot::framework::tenant;
namespace ff = cnetboot::framework::feature_flags;
namespace health = cnetboot::framework::health;

class faulty_locks final : public conc::lock_store
{
public:
    bool unavailable{};
    auto try_acquire(std::string_view, std::string_view, std::chrono::milliseconds)
        -> cnetmod::task<std::expected<bool, std::string>> override
    {
        if (unavailable)
            co_return std::unexpected{"offline"};
        co_return true;
    }
    auto extend(std::string_view, std::string_view, std::chrono::milliseconds)
        -> cnetmod::task<std::expected<bool, std::string>> override
    {
        co_return false;
    }
    auto release(std::string_view, std::string_view)
        -> cnetmod::task<std::expected<bool, std::string>> override
    {
        co_return false;
    }
};

class mock_tx_backend final : public tx::transaction_backend
{
public:
    int begins{0};
    bool throw_commit{};
    int commits{0};
    int rollbacks{0};

    auto begin() -> cnetmod::task<std::expected<void, std::string>> override
    {
        ++begins;
        co_return {};
    }
    auto commit() -> cnetmod::task<std::expected<void, std::string>> override
    {
        if (throw_commit)
            throw std::runtime_error("lost reply");
        ++commits;
        co_return {};
    }
    auto rollback() -> cnetmod::task<void> override
    {
        ++rollbacks;
        co_return;
    }
};

} // namespace

auto main() -> int
{
    int failures = 0;
    const auto check = [&failures](bool condition, std::string_view what) {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << what << '\n';
        }
    };

    // 1. Unit of Work commit + after_commit hook + rollback on failure.
    mock_tx_backend backend;
    auto shared = std::make_shared<mock_tx_backend>();
    auto factory = [shared] {
        return shared;
    };
    auto inner = tx::transactional<int>(
        factory,
        [](auto&, int n) -> cnetmod::task<std::expected<int, std::string>> {
            if (n < 0)
                co_return std::unexpected(std::string{"negative"});
            co_return n;
        });
    auto outer = tx::transactional<int>(
        factory,
        [&](auto& ctx, int n) -> cnetmod::task<std::expected<int, std::string>> {
            (void)co_await inner(n, &ctx);
            co_return n;
        });
    check(cnetmod::sync_wait(outer(3)).value_or(0) == 3 && shared->commits == 1, "one shared commit");
    check(!cnetmod::sync_wait(outer(-1)) && shared->rollbacks == 1, "nested failure marks rollback-only");
    mock_tx_backend probe;
    tx::unit_of_work work{probe};
    tx::transaction_report outcome;
    int later = 0;
    auto operation = [&](tx::transaction_scope& scope) -> cnetmod::task<std::expected<int, std::string>> {
        scope.after_commit([]() -> cnetmod::task<void> {
            throw std::runtime_error("hook");
            co_return;
        });
        scope.after_commit([&]() -> cnetmod::task<void> {
            ++later;
            co_return;
        });
        co_return 7;
    };
    probe.throw_commit = true;
    auto uncertain = cnetmod::sync_wait(work.execute<int>(operation, &outcome));
    check(
        !uncertain && outcome.state == tx::transaction_state::commit_unknown && probe.rollbacks == 1 &&
            later == 0,
        "commit exception triggers cleanup and reports uncertainty");
    probe.throw_commit = false;
    auto success = cnetmod::sync_wait(work.execute<int>(operation, &outcome));
    check(
        success.value_or(0) == 7 && outcome.state == tx::transaction_state::committed &&
            outcome.failed_hooks == 1 && later == 1 && probe.rollbacks == 1,
        "committed hooks isolated");
    tx::unit_of_work uow{backend};
    bool hook_ran = false;
    const auto ok_tx = cnetmod::sync_wait(uow.execute<int>(
        [&](tx::transaction_scope& scope) -> cnetmod::task<std::expected<int, std::string>> {
            scope.after_commit([&]() -> cnetmod::task<void> {
                hook_ran = true;
                co_return;
            });
            co_return 42;
        }));
    check(
        ok_tx.has_value() && *ok_tx == 42 && backend.commits == 1 && hook_ran,
        "unit_of_work commits and invokes after_commit hooks");

    bool bad_hook_ran = false;
    const auto fail_tx = cnetmod::sync_wait(uow.execute<int>(
        [&](tx::transaction_scope& scope) -> cnetmod::task<std::expected<int, std::string>> {
            scope.after_commit([&]() -> cnetmod::task<void> {
                bad_hook_ran = true;
                co_return;
            });
            co_return std::unexpected{"domain violation"};
        }));
    check(
        !fail_tx.has_value() && backend.rollbacks == 1 && !bad_hook_ran,
        "unit_of_work rolls back on error and skips after_commit hooks");

    // 2. Transactional Outbox retry, DLQ transition, and replay.
    auto outbox_store = std::make_shared<ob::in_memory_outbox_store>();
    ob::outbox_relay relay{
        outbox_store,
        {.batch_size = 16, .base_backoff_ms = 100, .max_backoff_ms = 1000}
    };
    bool should_fail = true;
    relay.register_handler(
        "order.created",
        [&](const ob::outbox_event&) -> cnetmod::task<std::expected<void, std::string>> {
            if (should_fail)
                co_return std::unexpected{"webhook 503"};
            co_return {};
        });
    const auto ev_id = cnetmod::sync_wait(outbox_store->append(
        ob::outbox_event{
            .tenant_id = "acme",
            .aggregate_type = "order",
            .aggregate_id = "o-1",
            .event_type = "order.created",
            .payload_json = "{}",
            .max_retries = 2,
            .next_attempt_at_ms = 1000,
        }));
    check(ev_id.has_value(), "outbox append succeeds");
    const auto p1 = cnetmod::sync_wait(relay.poll_once(1000));
    check(p1.has_value() && p1->retried == 1U, "first failure schedules retry with backoff");
    const auto p2 = cnetmod::sync_wait(relay.poll_once(1200));
    check(p2.has_value() && p2->dead_lettered == 1U, "exhausted retries move event to DLQ");

    should_fail = false;
    const auto replayed = cnetmod::sync_wait(outbox_store->replay_dead_letter(*ev_id, 2000));
    check(replayed.has_value() && *replayed, "DLQ event replays back to pending");
    const auto p3 = cnetmod::sync_wait(relay.poll_once(2000));
    check(p3.has_value() && p3->dispatched == 1U, "replayed event dispatches successfully");

    // 3. Distributed Job Scheduler prevents double execution when locked.
    auto lock_store = std::make_shared<conc::in_memory_lock_store>();
    auto locks = std::make_shared<conc::distributed_lock_manager>(lock_store);
    sched::distributed_job_scheduler scheduler{locks};
    int job_runs = 0;
    check(
        scheduler
            .register_job({
                .name = "cleanup",
                .interval = std::chrono::milliseconds{1000},
                .lock_ttl = std::chrono::milliseconds{5000},
                .handler = [&]() -> cnetmod::task<std::expected<void, std::string>> {
                    ++job_runs;
                    co_return {};
                },
            })
            .has_value(),
        "register scheduled job");

    const auto r_exec = cnetmod::sync_wait(scheduler.run_once("cleanup"));
    check(
        r_exec.has_value() && *r_exec == sched::job_run_outcome::executed && job_runs == 1,
        "scheduled job executes when unlocked");

    auto external_lease = cnetmod::sync_wait(locks->try_lock("job:cleanup"));
    const auto r_skip = cnetmod::sync_wait(scheduler.run_once("cleanup"));
    check(
        r_skip.has_value() && *r_skip == sched::job_run_outcome::skipped_locked && job_runs == 1,
        "scheduled job skips cleanly when another instance holds the lock");
    if (external_lease && *external_lease)
        (void)cnetmod::sync_wait((*external_lease)->release());

    {
        using namespace std::chrono_literals;
        auto loop = cnetmod::make_io_context();
        int invoked = 0;
        auto slow = [&]() -> cnetmod::task<std::expected<void, std::string>> {
            ++invoked;
            co_await cnetmod::async_sleep(*loop, 520ms);
            co_return {};
        };
        check(
            scheduler.register_job({.name = "slow", .interval = 1s, .lock_ttl = 240ms, .handler = slow})
                .has_value(),
            "register slow job");
        auto test = [&]() -> cnetmod::task<void> {
            auto contender = [&]() -> cnetmod::task<int> {
                co_await cnetmod::async_sleep(*loop, 350ms);
                auto r = co_await scheduler.run_once("slow");
                co_return r && *r == sched::job_run_outcome::skipped_locked;
            };
            auto owner = [&]() -> cnetmod::task<int> {
                auto r = co_await scheduler.run_once("slow");
                co_return r && *r == sched::job_run_outcome::executed;
            };
            auto [ran, skipped] = co_await cnetmod::when_all(owner(), contender());
            check(ran && skipped && invoked == 1, "renew job lock past original TTL");
            auto faulty = std::make_shared<faulty_locks>();
            sched::distributed_job_scheduler guarded{std::make_shared<conc::distributed_lock_manager>(
                faulty)};
            bool wrote = false;
            check(
                guarded
                    .register_job(
                        {.name = "checkpoint",
                            .lock_ttl = 90ms,
                            .guarded_handler = [&](sched::job_context job)
                                -> cnetmod::task<std::expected<void, std::string>> {
                                check(!job.owner.empty(), "lease identity supplied");
                                co_await cnetmod::async_sleep(*loop, 160ms);
                                if (!job.cancelled())
                                    wrote = true;
                                co_return {};
                            }})
                    .has_value(),
                "register guarded handler");
            const auto failed = co_await guarded.run_once("checkpoint");
            check(
                failed && *failed == sched::job_run_outcome::failed && !wrote &&
                    guarded.stats().front().lease_losses == 1,
                "lost lease cancels before write");
            faulty->unavailable = true;
            const auto offline = co_await guarded.run_once("checkpoint");
            check(!offline && guarded.stats().front().failures == 2, "acquisition errors counted");
            auto queue = std::make_shared<ob::in_memory_outbox_store>();
            ob::outbox_relay a{queue, {.lease_ttl = 240ms}}, b{queue};
            auto id = co_await queue->append({.event_type = "test"});
            int calls = 0;
            a.register_handler(
                "*",
                [&](const ob::outbox_event&) -> cnetmod::task<std::expected<void, std::string>> {
                    ++calls;
                    co_await cnetmod::async_sleep(*loop, 360ms);
                    auto other = co_await b.poll_once(360);
                    check(other && other->fetched == 0, "slow event remains owned beyond original TTL");
                    co_return {};
                });
            auto done = co_await a.poll_once(0);
            check(id && done && done->dispatched == 1 && calls == 1, "one confirmed delivery");
            loop->stop();
        };
        cnetmod::spawn(*loop, test());
        loop->run();
    }

    // 3b. Distributed Job Scheduler automatic periodic driver via start_all().
    {
        auto auto_sched = std::make_shared<sched::distributed_job_scheduler>(locks);
        int auto_runs = 0;
        check(
            auto_sched
                ->register_job({
                    .name = "multipart-gc",
                    .interval = std::chrono::milliseconds{5},
                    .lock_ttl = std::chrono::milliseconds{5000},
                    .handler = [&]() -> cnetmod::task<std::expected<void, std::string>> {
                        ++auto_runs;
                        co_return {};
                    },
                    .run_immediately = true,
                })
                .has_value(),
            "register auto-scheduled multipart-gc job");

        int sleep_ticks = 0;
        std::vector<
            std::function<cnetmod::task<std::expected<void, std::error_code>>(cnetmod::cancel_token&)>>
            tasks;
        const auto started = auto_sched->start_all(
            [&](std::string,
                std::function<cnetmod::task<std::expected<void, std::error_code>>(cnetmod::cancel_token&)>
                    fn) -> std::expected<void, std::error_code> {
                check(!auto_sched->stats().empty(), "spawner may inspect scheduler");
                tasks.push_back(std::move(fn));
                return {};
            },
            [&](std::chrono::milliseconds, cnetmod::cancel_token& tok) -> cnetmod::task<bool> {
                if (++sleep_ticks >= 2)
                {
                    tok.cancel();
                    co_return false;
                }
                co_return true;
            });
        check(
            started.has_value() && *started == 1U && auto_sched->is_started() && tasks.size() == 1U,
            "start_all spawns periodic loop for registered job");
        cnetmod::cancel_token tok;
        (void)cnetmod::sync_wait(tasks.front()(tok));
        check(auto_runs == 2, "auto-scheduled job executed immediately and on interval tick");
        check(!auto_sched->has_stalled_jobs(), "active job is not reported as stalled");
        auto_sched->stop();
        check(
            !auto_sched->is_started() && !auto_sched->stats().front().scheduled,
            "stop releases host hooks");
        auto partial = std::make_shared<sched::distributed_job_scheduler>(locks);
        for (const auto name : {"first", "second"})
            check(
                partial
                    ->register_job(
                        {.name = name,
                            .handler = [&]() -> cnetmod::task<std::expected<void, std::string>> {
                                ++auto_runs;
                                co_return {};
                            },
                            .run_immediately = true})
                    .has_value(),
                "register before partial failure");
        auto started_partial = partial->start_all(
            [&](std::string, auto fn) -> std::expected<void, std::error_code> {
                if (tasks.size() > 1)
                    return std::unexpected{std::make_error_code(std::errc::io_error)};
                tasks.push_back(std::move(fn));
                return {};
            },
            [](std::chrono::milliseconds, cnetmod::cancel_token&) -> cnetmod::task<bool> {
                co_return false;
            });
        check(!started_partial && !partial->is_started(), "failed spawn rolls back scheduler");
        cnetmod::cancel_token other;
        if (tasks.size() == 2)
            (void)cnetmod::sync_wait(tasks.back()(other));
        check(auto_runs == 2, "abandoned generation cannot execute");
    }

    {
        auto reentrant = std::make_shared<sched::distributed_job_scheduler>(locks);
        auto handler = []() -> cnetmod::task<std::expected<void, std::string>> {
            co_return {};
        };
        check(
            reentrant->register_job({.name = "first", .handler = handler}).has_value(),
            "register before reentrant start");
        std::size_t spawned{};
        auto start = reentrant->start_all(
            [&](std::string, auto) -> std::expected<void, std::error_code> {
                if (++spawned == 1)
                    check(
                        reentrant->register_job({.name = "nested", .handler = handler}).has_value(),
                        "spawner can register another job");
                return {};
            },
            [](std::chrono::milliseconds, cnetmod::cancel_token&) -> cnetmod::task<bool> {
                co_return false;
            });
        check(
            start && *start == 2 && spawned == 2 && reentrant->stats().size() == 2,
            "startup schedules nested registrations exactly once");
        reentrant->stop();
    }

    // 4. Tenant middleware + scoped cache key.
    check(ten::scoped_cache_key("acme", "user:1") == "t:acme:user:1", "tenant cache key scoping");
    {
        auto io = cnetmod::make_io_context();
        cnetmod::socket peer;
        cnetmod::http::response resp;
        cnetmod::http::header_map hdrs{{"X-Tenant-ID", "acme_01"}};
        cnetmod::http::request_context req{*io, peer, "GET", "/ping", hdrs, {}, resp, {}};
        std::string observed_tenant;
        auto mw = ten::tenant_middleware();
        cnetmod::sync_wait(mw(req, [&]() -> cnetmod::task<void> {
            observed_tenant = std::string{ten::current_tenant(req)};
            co_return;
        }));
        check(
            observed_tenant == "acme_01" && resp.get_header("X-Tenant-ID") == "acme_01",
            "tenant middleware binds and echoes valid tenant id");
    }
    {
        auto io = cnetmod::make_io_context();
        cnetmod::socket peer;
        cnetmod::http::response resp;
        cnetmod::http::header_map hdrs{{"X-Tenant-ID", "BAD TENANT!"}};
        cnetmod::http::request_context req{*io, peer, "GET", "/ping", hdrs, {}, resp, {}};
        auto mw = ten::tenant_middleware();
        cnetmod::sync_wait(mw(req, []() -> cnetmod::task<void> { co_return; }));
        check(resp.status_code() == 400, "invalid tenant id rejected with 400");
    }

    // 5. Feature Flags allowlists, deterministic bucketing, hot reload.
    {
        ff::feature_flag_service concurrent;
        std::barrier ready{4};
        {
            std::vector<std::jthread> writers;
            for (int i = 0; i < 4; ++i)
                writers.emplace_back([&, i] {
                    ready.arrive_and_wait();
                    for (int j = 0; j < 24; ++j)
                        concurrent.upsert({.key = std::format("{}-{}", i, j), .enabled = true});
                });
        }
        check(
            concurrent.snapshot().size() == 96,
            "concurrent snapshot writers preserve independent changes");
    }
    ff::feature_flag_service flags;
    flags.upsert({
        .key = "new_checkout",
        .enabled = true,
        .rollout_percentage = 0,
        .tenant_allowlist = {"vip_tenant"},
        .user_allowlist = {"u_42"},
    });
    check(
        flags.is_enabled("new_checkout", {.tenant_id = "vip_tenant"}),
        "tenant allowlist enables feature flag");
    check(
        flags.is_enabled("new_checkout", {.tenant_id = "other", .user_id = "u_42"}),
        "user allowlist enables feature flag");
    check(
        !flags.is_enabled("new_checkout", {.tenant_id = "other", .user_id = "u_99"}),
        "non-allowlisted user disabled at 0% rollout");

    // 6. Deep readiness probe aggregator.
    auto agg = std::make_shared<health::readiness_aggregator>();
    agg->add_check("mysql", true, []() -> cnetmod::task<health::probe_check_result> {
        co_return health::probe_check_result{.healthy = true, .detail = "v7"};
    });
    agg->add_check("redis", true, []() -> cnetmod::task<health::probe_check_result> {
        co_return health::probe_check_result{.healthy = false, .detail = "timeout"};
    });
    const auto rep = cnetmod::sync_wait(agg->evaluate());
    check(
        !rep.ready && rep.checks.size() == 2U &&
            rep.to_json().find("\"status\":\"DOWN\"") != std::string::npos,
        "readiness probe reports DOWN when required dependency is unhealthy");

    return failures == 0 ? 0 : 1;
}
