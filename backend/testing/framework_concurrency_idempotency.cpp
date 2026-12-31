import std;
import cnetboot.framework.error;
import cnetmod.coro.task;
import cnetmod.core.socket;
import cnetmod.io.io_context;
import cnetmod.protocol.http;
import cnetboot.framework.concurrency.distributed_lock;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.rate_limit;

namespace {

namespace conc = cnetboot::framework::concurrency;
namespace web = cnetboot::framework::web;

class failing_rl_store final : public web::distributed_rate_limit_store
{
public:
    auto allow(std::string_view, double, double)
        -> cnetmod::task<std::expected<web::rate_limit_decision, std::string>> override
    {
        co_return std::unexpected{"redis offline"};
    }
};

class fixed_rl_store final : public web::distributed_rate_limit_store
{
public:
    bool allow_next{true};
    std::int64_t remaining{4};

    auto allow(std::string_view, double, double burst)
        -> cnetmod::task<std::expected<web::rate_limit_decision, std::string>> override
    {
        co_return web::rate_limit_decision{
            .allowed = allow_next,
            .limit = static_cast<std::int64_t>(burst),
            .remaining = allow_next ? remaining : 0,
            .retry_after_seconds = allow_next ? 0 : 3,
        };
    }
};

struct http_result
{
    int status{};
    std::string body;
    std::string replayed_header;
    std::string rl_limit;
    std::string rl_remaining;
    std::string retry_after;
};

auto run_mw(
    const cnetmod::http::middleware_fn& mw,
    cnetmod::http::endpoint_metadata metadata,
    cnetmod::http::header_map headers,
    std::function<cnetmod::task<void>(cnetmod::http::request_context&)> handler) -> http_result
{
    auto io = cnetmod::make_io_context();
    cnetmod::socket peer;
    cnetmod::http::response resp;
    cnetmod::http::route_params params;
    cnetmod::http::endpoint ep;
    ep.pattern = "/orders";
    ep.metadata = std::move(metadata);
    params.matched = &ep;
    cnetmod::http::request_context req{*io, peer, "POST", "/orders", headers, {}, resp, std::move(params)};
    cnetmod::sync_wait(mw(req, [&]() -> cnetmod::task<void> { co_await handler(req); }));
    return http_result{
        .status = resp.status_code(),
        .body = std::string{resp.body()},
        .replayed_header = std::string{resp.get_header("X-Idempotent-Replayed")},
        .rl_limit = std::string{resp.get_header("X-RateLimit-Limit")},
        .rl_remaining = std::string{resp.get_header("X-RateLimit-Remaining")},
        .retry_after = std::string{resp.get_header("Retry-After")},
    };
}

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

    // 1. Distributed lock mutual exclusion, extend, and CAS release.
    auto lock_store = std::make_shared<conc::in_memory_lock_store>();
    conc::distributed_lock_manager locks{lock_store};
    auto first = cnetmod::sync_wait(locks.try_lock("order:42"));
    check(first.has_value() && first->has_value() && (*first)->active(), "first lock acquisition succeeds");
    auto second = cnetmod::sync_wait(locks.try_lock("order:42"));
    check(second.has_value() && !second->has_value(), "second concurrent lock acquisition is rejected");
    auto extended = cnetmod::sync_wait((*first)->extend(std::chrono::milliseconds{60000}));
    check(extended.has_value() && *extended, "lock lease extends cleanly");
    auto wrong_release = cnetmod::sync_wait(lock_store->release((*first)->key(), "wrong-token"));
    check(wrong_release.has_value() && !*wrong_release, "wrong fencing token cannot release lock");
    auto released = cnetmod::sync_wait((*first)->release());
    check(released.has_value() && *released, "owner fencing token releases lock");
    auto third = cnetmod::sync_wait(locks.try_lock("order:42"));
    check(third.has_value() && third->has_value(), "lock can be re-acquired after release");

    using code = cnetboot::framework::error::error_code;
    auto failing = [](std::stop_token) -> cnetmod::task<std::expected<int, code>> {
        throw std::runtime_error{"callback failure"};
        co_return 0;
    };
    auto failed = cnetmod::sync_wait(locks.execute<int>("order:43", failing));
    auto ok = [](std::stop_token) -> cnetmod::task<std::expected<int, code>> {
        co_return 42;
    };
    auto retry = cnetmod::sync_wait(locks.execute<int>("order:43", ok));
    check(
        !failed && failed.error() == code::system_commit_unknown && retry && *retry == 42,
        "exceptions release the lease and preserve typed retry results");
    auto expire = [](std::stop_token) -> cnetmod::task<std::expected<int, code>> {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        co_return 1;
    };
    auto expired = cnetmod::sync_wait(
        locks.execute<int>("order:44", expire, {.ttl = std::chrono::milliseconds{1}}));
    check(
        !expired && expired.error() == code::system_commit_unknown,
        "an expired owner cannot acknowledge a successful mutation");

    // 2. Idempotency middleware: execute once, replay on duplicate, abandon on 500.
    auto idem_store = std::make_shared<web::in_memory_idempotency_store>();
    auto idem_mw = web::idempotency_middleware(idem_store);
    int handler_calls = 0;
    const auto meta = web::with_idempotency({}, 3600, false);

    const auto r1 = run_mw(
        idem_mw,
        meta,
        {{"Idempotency-Key", "req-1"}},
        [&](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            ++handler_calls;
            req.resp()
                .set_status(201)
                .set_header("Content-Type", "application/json")
                .set_body(std::string_view{"{\"id\":1}"});
            co_return;
        });
    check(
        r1.status == 201 && r1.replayed_header == "false" && handler_calls == 1,
        "first idempotent request executes handler");

    const auto r2 = run_mw(
        idem_mw,
        meta,
        {{"Idempotency-Key", "req-1"}},
        [&](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            ++handler_calls;
            req.resp().set_status(200).set_body(std::string_view{"should-not-run"});
            co_return;
        });
    check(
        r2.status == 201 && r2.body == "{\"id\":1}" && r2.replayed_header == "true" && handler_calls == 1,
        "duplicate idempotent request replays cached response without re-running handler");

    const auto r_err = run_mw(
        idem_mw,
        meta,
        {{"Idempotency-Key", "req-500"}},
        [&](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            req.resp().set_status(500).set_body(std::string_view{"boom"});
            co_return;
        });
    check(r_err.status == 500, "500 response returned");
    const auto r_retry = run_mw(
        idem_mw,
        meta,
        {{"Idempotency-Key", "req-500"}},
        [&](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            req.resp().set_status(200).set_body(std::string_view{"recovered"});
            co_return;
        });
    check(
        r_retry.status == 200 && r_retry.body == "recovered",
        "500 abandons idempotency key so retry succeeds");

    // 3. Distributed rate limiter headers + failover when Redis is offline.
    web::edge_options edge{};
    edge.rate_limits.login = {.rate_per_second = 1.0, .burst = 5.0};
    auto fixed_store = std::make_shared<fixed_rl_store>();
    auto dist_mw = web::distributed_rate_limit_middleware(edge, fixed_store);
    const auto rl_meta = web::with_rate_limit({}, web::rate_limit_policy::login);

    const auto rl_ok =
        run_mw(dist_mw, rl_meta, {}, [](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            req.resp().set_status(200);
            co_return;
        });
    check(
        rl_ok.status == 200 && rl_ok.rl_limit == "5" && rl_ok.rl_remaining == "4",
        "distributed rate limiter emits standard X-RateLimit headers");

    fixed_store->allow_next = false;
    const auto rl_429 =
        run_mw(dist_mw, rl_meta, {}, [](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            req.resp().set_status(200);
            co_return;
        });
    check(
        rl_429.status == 429 && rl_429.retry_after == "3",
        "distributed rate limiter returns 429 with Retry-After");

    auto failover_mw = web::distributed_rate_limit_middleware(edge, std::make_shared<failing_rl_store>());
    const auto rl_fallback =
        run_mw(failover_mw, rl_meta, {}, [](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            req.resp().set_status(200);
            co_return;
        });
    check(
        rl_fallback.status == 200,
        "distributed rate limiter fails over cleanly to local limiter when store errors");

    return failures == 0 ? 0 : 1;
}
