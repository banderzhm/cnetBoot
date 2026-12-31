
import std;
import cnetmod.core.net_init;
import cnetboot.framework.concurrency.distributed_lock;
import cnetmod.core.socket;
import cnetmod.protocol.http;
import cnetboot.framework.web.redis_stores;
import cnetboot.framework.web.idempotency;
import cnetmod.coro;
import cnetmod.io;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.error;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.security.jwt_security;
import cnetboot.system.service.login_guard;

namespace {

using error_code = cnetboot::framework::error::error_code;
constexpr int k_skipped = 77;

auto environment_or(const char* name, std::string fallback) -> std::string
{
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::string{value} : std::move(fallback);
}

auto pool_parameters(std::string host, std::uint16_t port) -> cnetmod::redis::pool_params
{
    return {.host = std::move(host),
        .port = port,
        .initial_size = 1,
        .max_size = 2,
        .connect_timeout = std::chrono::milliseconds{500},
        .pool_timeout = std::chrono::milliseconds{500},
        .retry_interval = std::chrono::milliseconds{100},
        .ping_interval = std::chrono::hours{1}};
}


auto unique_prefix() -> std::string
{
    return std::format("cnetboot-test:{}:identity:",
        std::chrono::steady_clock::now().time_since_epoch().count());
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
    int total_{};
    int failed_{};
};

template <typename Body>
void run_with_pool(cnetmod::io_context& io, cnetmod::redis::pool_params params, Body body)
{
    cnetmod::redis::connection_pool pool{io, std::move(params)};
    bool run_finished = false;
    auto runner = [&]() -> cnetmod::task<void>
    {
        co_await pool.async_run();
        run_finished = true;
    };
    auto driver = [&]() -> cnetmod::task<void>
    {
        co_await body(pool);
        co_await pool.cancel();
        while (!run_finished)
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{1});
        io.stop();
    };
    cnetmod::spawn(io, runner());
    cnetmod::spawn(io, driver());
    io.run();
    io.restart();
}

auto exercise_guard(std::shared_ptr<cnetmod::redis::redis_template> store,
    assertions& expect) -> cnetmod::task<void>
{
    cnetboot::system::login_guard guard{store,
        cnetboot::system::login_protection_options{
            .max_account_failures = 2,
            .max_client_failures = 3,
            .window_seconds = 60,
            .lock_seconds = 60}};
    const std::string client{"203.0.113.10"};

    expect.check((co_await guard.admit("alice", client)).has_value(),
        "a fresh account and client are admitted");
    co_await guard.record_failure("alice", client);
    expect.check((co_await guard.admit("alice", client)).has_value(),
        "one failure stays below the account threshold");
    co_await guard.record_failure("alice", client);
    const auto locked = co_await guard.admit("alice", client);
    expect.check(!locked && locked.error() == error_code::auth_account_locked,
        "the account locks at its failure threshold");
    const auto elsewhere = co_await guard.admit("alice", "198.51.100.20");
    expect.check(!elsewhere && elsewhere.error() == error_code::auth_account_locked,
        "an account lock holds for every client address");

    expect.check((co_await guard.admit("bob", client)).has_value(),
        "another account from the same client is admitted below the client threshold");
    co_await guard.record_failure("bob", client);
    const auto client_locked = co_await guard.admit("carol", client);
    expect.check(!client_locked && client_locked.error() == error_code::auth_account_locked,
        "a client that fails across accounts locks at the client threshold");

    co_await guard.record_failure("dave", "192.0.2.1");
    co_await guard.record_success("dave");
    co_await guard.record_failure("dave", "192.0.2.1");
    expect.check((co_await guard.admit("dave", "192.0.2.1")).has_value(),
        "a successful login resets the account failure count");
}

auto exercise_sessions(std::shared_ptr<cnetmod::redis::redis_template> store,
    assertions& expect) -> cnetmod::task<void>
{
    cnetboot::security::jwt_session_store sessions{store, std::chrono::seconds{60}};
    const cnetboot::security::jwt_session_record record{
        .user_id = 42, .username = "alice", .department_id = 7};

    auto opened = co_await sessions.open(record);
    expect.check(opened.has_value() && opened->size() == 32,
        "open returns a 128-bit hex session id");
    if (!opened)
        co_return;
    auto touched = co_await sessions.touch(*opened);
    expect.check(touched && *touched && (*touched)->user_id == 42 &&
            (*touched)->username == "alice" && (*touched)->department_id == 7,
        "touch reads the session record back");

    auto rotated = co_await sessions.rotate(*opened, record);
    expect.check(rotated.has_value() && *rotated != *opened,
        "rotate issues a different session id");
    if (!rotated)
        co_return;
    const auto repeated = co_await sessions.rotate(*opened, record);
    expect.check(!repeated &&
            repeated.error() == error_code::auth_token_invalid,
        "a refresh token can rotate its session only once");
    auto old_session = co_await sessions.touch(*opened);
    expect.check(old_session && !*old_session,
        "the rotated-out session is gone immediately");
    auto new_session = co_await sessions.touch(*rotated);
    expect.check(new_session && *new_session, "the rotated-in session is live");

    expect.check((co_await sessions.revoke(*rotated)).has_value(), "revoke succeeds");
    auto revoked = co_await sessions.touch(*rotated);
    expect.check(revoked && !*revoked, "a revoked session is gone immediately");
    expect.check((co_await sessions.revoke(*rotated)).has_value(), "revoke is idempotent");
}

auto exercise_redis_stream_mq(
    const std::shared_ptr<cnetmod::redis::redis_template>& store,
    assertions& expect) -> cnetmod::task<void>
{
    namespace cfg = cnetboot::framework::config;
    namespace mq = cnetboot::framework::mq;

    const auto prefix = std::format("cnetboot-mqtest-{}",
        std::chrono::steady_clock::now().time_since_epoch().count());

    mq::redis_stream_message_queue node1{*store, cfg::mq_options{
        .backend = "redis_stream",
        .topic_prefix = prefix,
        .consumer_group = "workers",
        .consumer_name = "node-1",
        .stream_maxlen = 1000,
        .batch_size = 10,
    }};
    mq::redis_stream_message_queue node2{*store, cfg::mq_options{
        .backend = "redis_stream",
        .topic_prefix = prefix,
        .consumer_group = "workers",
        .consumer_name = "node-2",
        .stream_maxlen = 1000,
        .batch_size = 10,
    }};

    // 1. Publish 3 messages via XADD
    const auto id1 = co_await node1.publish({
        .topic = "events",
        .tenant_id = "acme",
        .event_type = "billing.invoice.paid",
        .payload_json = "{\"seq\":1}",
    });
    const auto id2 = co_await node1.publish({
        .topic = "events",
        .tenant_id = "acme",
        .event_type = "billing.invoice.paid",
        .payload_json = "{\"seq\":2}",
    });
    const auto id3 = co_await node1.publish({
        .topic = "events",
        .tenant_id = "globex",
        .event_type = "tenant.suspended",
        .payload_json = "{\"seq\":3}",
    });
    expect.check(id1.has_value() && id2.has_value() && id3.has_value(),
        "redis_stream XADD publishes messages and returns stream IDs");

    // 2. Consumer node-1 claims first 2 messages via XREADGROUP + XACK
    std::vector<std::string> seen1;
    const auto c1 = co_await node1.consume_batch("events", 2,
        [&seen1](const mq::mq_message& m)
            -> cnetmod::task<std::expected<void, std::string>>
        {
            seen1.push_back(std::format("{}:{}:{}", m.tenant_id, m.event_type, m.payload_json));
            co_return {};
        });
    expect.check(c1.has_value() && *c1 == 2 && seen1.size() == 2 &&
            seen1[0] == "acme:billing.invoice.paid:{\"seq\":1}" &&
            seen1[1] == "acme:billing.invoice.paid:{\"seq\":2}",
        "redis_stream node-1 consumes & ACKs first 2 messages in order");

    // 3. Consumer node-2 in the SAME consumer group claims the remaining 3rd message
    std::vector<std::string> seen2;
    const auto c2 = co_await node2.consume_batch("events", 5,
        [&seen2](const mq::mq_message& m)
            -> cnetmod::task<std::expected<void, std::string>>
        {
            seen2.push_back(std::format("{}:{}:{}", m.tenant_id, m.event_type, m.payload_json));
            co_return {};
        });
    expect.check(c2.has_value() && *c2 == 1 && seen2.size() == 1 &&
            seen2[0] == "globex:tenant.suspended:{\"seq\":3}",
        "redis_stream node-2 load-balances remaining message in shared consumer group");

    // 4. Subsequent consume returns 0 (no duplicate delivery after XACK)
    const auto c3 = co_await node1.consume_batch("events", 5,
        [](const mq::mq_message&) -> cnetmod::task<std::expected<void, std::string>> {
            co_return {};
        });
    expect.check(c3.has_value() && *c3 == 0,
        "redis_stream returns 0 after all messages are ACKed (no duplicates)");

    const auto retry_id = co_await node1.publish({
        .topic = "events", .tenant_id = "acme", .event_type = "retry", .payload_json = "{}"});
    const auto failed = co_await node1.consume_batch("events", 1,
        [](const mq::mq_message&) -> cnetmod::task<std::expected<void, std::string>> {
            co_return std::unexpected{"delivery failed"};
        });
    expect.check(retry_id && failed && *failed == 0, "failed handler leaves entry pending");
    if (!retry_id)
        co_return;
    const auto stream = prefix + ":mq:events";
    auto age = store->pipeline();
    const std::vector<std::string> age_cmd{
        "XCLAIM", stream, "workers", "node-1", "0", *retry_id, "IDLE", "120000", "JUSTID"};
    age.raw_command(age_cmd);
    (void)co_await store->execute(age);
    std::string recovered;
    const auto claimed = co_await node2.consume_batch("events", 1,
        [&recovered](const mq::mq_message& msg) -> cnetmod::task<std::expected<void, std::string>> {
            recovered = msg.id;
            co_return {};
        });
    expect.check(claimed && *claimed == 1 && recovered == *retry_id,
        "a second consumer reclaims and acknowledges the original pending ID");

    const auto race_id = co_await node1.publish({
        .topic = "events", .tenant_id = "acme", .event_type = "race", .payload_json = "{}"});
    const auto raced = co_await node1.consume_batch("events", 1,
        [&](const mq::mq_message& msg) -> cnetmod::task<std::expected<void, std::string>> {
            auto ack = store->pipeline();
            const std::vector<std::string> cmd{"XACK", stream, "workers", msg.id};
            ack.raw_command(cmd);
            (void)co_await store->execute(ack);
            co_return {};
        });
    expect.check(race_id && !raced && raced.error().contains("XACK"),
        "zero XACK count is not reported as successful delivery");
}

} // namespace

auto main() -> int
{
    cnetmod::net_init network;
    const auto host = environment_or("CNETBOOT_TEST_REDIS_HOST", "127.0.0.1");
    const auto port = static_cast<std::uint16_t>(
        std::stoi(environment_or("CNETBOOT_TEST_REDIS_PORT", "6379")));
    auto io = cnetmod::make_io_context();
    if (!io)
        return 1;

    assertions expect;
    bool reachable = false;
    run_with_pool(*io, pool_parameters(host, port),
        [&](cnetmod::redis::connection_pool& pool) -> cnetmod::task<void>
        {
            cnetmod::redis::redis_template probe{pool, {}, {}, {}, io.get()};
            reachable = (co_await probe.get("cnetboot-test:probe")).has_value();
            if (!reachable)
                co_return;
            auto store = std::make_shared<cnetmod::redis::redis_template>(
                cnetmod::redis::redis_template{pool, {.ns = {.prefix = unique_prefix()}},
                    {}, {}, io.get()});
            namespace web = cnetboot::framework::web;
            using namespace std::chrono_literals;
            namespace conc = cnetboot::framework::concurrency;
            conc::distributed_lock_manager owner{std::make_shared<conc::redis_lock_store>(*store)};
            conc::distributed_lock_manager peer{std::make_shared<conc::redis_lock_store>(*store)};
            const auto key = unique_prefix() + "invoice";
            auto slow = [&](std::stop_token stop) -> cnetmod::task<std::expected<int, error_code>> {
                co_await cnetmod::async_sleep(*io, 750ms);
                auto blocked = co_await peer.try_lock(key);
                if (!blocked || *blocked || stop.stop_requested())
                    co_return std::unexpected{error_code::upstream_unavailable};
                co_return 7;
            };
            auto renewed = co_await owner.execute<int>(key, slow, {.ttl = 450ms});
            auto next = co_await peer.try_lock(key);
            expect.check(renewed && *renewed == 7 && next && *next,
                "Redis renews an active callback beyond TTL and releases it for the next owner");
            if (next && *next) (void)co_await (**next).release();
            bool canceled = false;
            auto lose = [&](std::stop_token stop) -> cnetmod::task<std::expected<int, error_code>> {
                const std::array<std::string, 1> keys{"cnetboot:lock:" + key};
                const std::array<std::string, 0> args{};
                (void)co_await store->eval_integer("return redis.call('DEL',KEYS[1])", keys, args);
                co_await cnetmod::async_sleep(*io, 350ms);
                canceled = stop.stop_requested();
                co_return 1;
            };
            auto lost = co_await owner.execute<int>(key, lose, {.ttl = 450ms});
            expect.check(canceled && !lost && lost.error() == error_code::system_commit_unknown,
                "losing Redis ownership signals cancellation and suppresses success");
            web::redis_idempotency_store a{*store}, b{*store};
            auto first = co_await a.claim("lease", 1s);
            co_await cnetmod::async_sleep(*io, 1200ms);
            auto second = co_await b.claim("lease", 60s);
            expect.check(first && second && !first->owner.empty() && !second->owner.empty() &&
                first->owner != second->owner, "expired owner is replaced");
            if (!first || !second) co_return;
            expect.check(!(co_await a.renew("lease", first->owner, 10s)) &&
                (co_await b.renew("lease", second->owner, 10s)), "only the new owner can renew");
            const web::cached_idempotent_response marker{.status_code = 500, .content_type = "internal/commit-unknown"};
            expect.check((co_await b.complete("lease", second->owner, marker, 0s)).has_value(),
                "commit-unknown marker saved");
            co_await a.abandon("lease", first->owner);
            const web::cached_idempotent_response late{};
            auto overwritten = co_await a.complete("lease", first->owner, late, 60s);
            auto replay = co_await b.claim("lease", 10s);
            expect.check(!overwritten && replay && replay->replay && replay->replay->status_code == 500,
                "late abandon and completion preserve the new owner's marker");
            auto middleware = web::idempotency_middleware(
                std::make_shared<web::redis_idempotency_store>(*store), {.in_progress_ttl_seconds = 1});
            int runs = 0;
            auto request = [&]() -> cnetmod::task<int> {
                cnetmod::socket peer;
                cnetmod::http::response response;
                cnetmod::http::endpoint ep;
                ep.pattern = "/slow";
                ep.metadata = web::with_idempotency({}, 60, true);
                cnetmod::http::route_params params;
                params.matched = &ep;
                cnetmod::http::header_map headers{{"Idempotency-Key", "slow"}};
                cnetmod::http::request_context req{*io, peer, "POST", "/slow", headers, {}, response, std::move(params)};
                auto handler = [&]() -> cnetmod::task<void> {
                    ++runs;
                    co_await cnetmod::async_sleep(*io, 1450ms);
                    response.set_status(201).set_body(std::string_view{"ok"});
                };
                co_await middleware(req, handler);
                co_return response.status_code();
            };
            auto duplicate = [&]() -> cnetmod::task<int> {
                co_await cnetmod::async_sleep(*io, 1150ms);
                co_return co_await request();
            };
            auto [created, conflict] = co_await cnetmod::when_all(request(), duplicate());
            auto status = co_await request();
            expect.check(runs == 1 && created == 201 && conflict == 409 && status == 201,
                "long handler renews its one-second lease and publishes a replay");
            co_await exercise_guard(store, expect);
            co_await exercise_sessions(store, expect);
            co_await exercise_redis_stream_mq(store, expect);
        });
    if (!reachable)
    {
        std::println("identity_sessions: Redis {}:{} unreachable -> skipped", host, port);
        return k_skipped;
    }


    run_with_pool(*io, pool_parameters("127.0.0.1", 1),
        [&](cnetmod::redis::connection_pool& pool) -> cnetmod::task<void>
        {
            auto store = std::make_shared<cnetmod::redis::redis_template>(
                cnetmod::redis::redis_template{pool, {.ns = {.prefix = unique_prefix()}},
                    {}, {}, io.get()});
            cnetboot::system::login_guard guard{store, {}};
            const auto admitted = co_await guard.admit("alice", "203.0.113.10");
            expect.check(!admitted && admitted.error() == error_code::upstream_unavailable,
                "login guard fails closed without Redis");
            cnetboot::security::jwt_session_store sessions{store, std::chrono::seconds{60}};
            const auto touched = co_await sessions.touch(std::string(32, 'a'));
            expect.check(!touched && touched.error() == error_code::upstream_unavailable,
                "session lookup fails closed without Redis");
        });
    return expect.report("identity_sessions");
}
