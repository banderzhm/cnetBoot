import std;
import cnetboot.framework.security.current_user;
import cnetmod.coro.task;
import cnetmod.coro.spawn;
import cnetmod.coro.channel;
import cnetmod.io;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.cache.tiered_cache;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace tenant_mod = cnetboot::tenant;
namespace storage = cnetboot::framework::storage;
namespace cache = cnetboot::framework::cache;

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
        std::println("framework_saas_commercial_suite: {} checks, {} failures", total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

[[nodiscard]] auto make_scope(std::string tenant_id) -> saas::tenant_scope
{
    auto cap = std::make_shared<saas::tenant_capsule>(
        saas::tenant_capsule{.tenant_id = std::move(tenant_id), .plan = "pro"});
    return *saas::tenant_scope_issuer::issue(std::move(cap));
}

auto check_api_keys_and_webhooks(checklist& expect) -> cnetmod::task<void>
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    auto store = std::make_shared<tenant_mod::api_key_store>();
    tenant_mod::api_key_service service{store};
    auto& keys = *store;
    const auto issued = co_await keys.issue(acme, "prod-sdk", {"chat:write", "models:read"}, 60'000);
    expect.check(
        issued.plaintext.starts_with("cnb_live_") && issued.record.tenant_id == "acme" &&
            issued.record.has_scope("chat:write") && !issued.record.has_scope("admin:all"),
        "issued API key has expected prefix, tenant binding, and scopes");

    const auto authed = co_await keys.authenticate(issued.plaintext, issued.record.created_at_ms + 1000);
    expect.check(
        authed.has_value() && authed->key_id == issued.record.key_id,
        "valid API key authenticates cleanly");

    const auto identity = co_await service.authenticate(issued.plaintext);
    expect.check(
        identity && identity->tenant_id == "acme" && identity->principal.username == "apikey:prod-sdk" &&
            identity->principal.roles == std::vector<std::string>{"api_key"} &&
            identity->principal.permissions == std::vector<std::string>{"chat:write", "models:read"},
        "API key service preserves tenant and granted permissions");
    const auto expired = co_await keys.authenticate(issued.plaintext, issued.record.expires_at_ms + 1);
    expect.check(
        !expired && expired.error() == error_code::auth_token_expired,
        "expired API key is rejected");

    expect.check(
        !(co_await keys.revoke(globex, issued.record.key_id)),
        "another tenant cannot revoke acme's API key");
    expect.check(
        (co_await keys.revoke(acme, issued.record.key_id)),
        "owning tenant can revoke its own API key");
    expect.check(
        !(co_await service.authenticate(issued.plaintext)) &&
            !(co_await keys.authenticate(issued.plaintext)).has_value(),
        "revoked API key no longer authenticates");

    // Signed webhook dispatch with strict tenant isolation.
    std::vector<tenant_mod::webhook_delivery> deliveries;
    tenant_mod::webhook_dispatcher dispatcher{
        [&deliveries](const tenant_mod::webhook_delivery& delivery) -> cnetmod::task<bool> {
            deliveries.push_back(delivery);
            co_return true;
        }
    };
    co_await dispatcher.register_subscription(
        acme,
        tenant_mod::webhook_subscription{
            .subscription_id = "sub-1",
            .endpoint_url = "https://acme.example/hook",
            .signing_secret = "whsec_test_secret_123",
            .events = {"ai.usage.settled"},
        });
    co_await dispatcher.register_subscription(
        globex,
        tenant_mod::webhook_subscription{
            .subscription_id = "sub-2",
            .endpoint_url = "https://globex.example/hook",
            .signing_secret = "whsec_other",
            .events = {"*"},
        });

    const auto count = co_await dispatcher.dispatch(acme, "ai.usage.settled", R"({"amount":42})");
    expect.check(
        count == 1 && deliveries.size() == 1 && deliveries[0].tenant_id == "acme" &&
            deliveries[0].signature.starts_with("v1="),
        "webhook dispatches only to matching tenant and event");
    expect.check(
        tenant_mod::verify_webhook_signature(
            "whsec_test_secret_123",
            deliveries[0].timestamp_sec,
            deliveries[0].payload,
            deliveries[0].signature),
        "HMAC-SHA256 webhook signature verifies");
    expect.check(
        !tenant_mod::verify_webhook_signature(
            "whsec_wrong",
            deliveries[0].timestamp_sec,
            deliveries[0].payload,
            deliveries[0].signature),
        "wrong secret fails HMAC-SHA256 verification");

    tenant_mod::webhook_dispatcher partial{
        [](const tenant_mod::webhook_delivery& delivery) -> cnetmod::task<bool> {
            co_return delivery.subscription_id == "ok";
        }
    };
    const auto none = co_await partial.dispatch_report(acme, "event", "{}");
    expect.check(none.complete() && none.matched == 0, "no subscription requires no retry");
    for (const auto id : {"ok", "failed"})
        co_await partial.register_subscription(
            acme,
            tenant_mod::webhook_subscription{
                .subscription_id = id,
                .endpoint_url = "https://example.org/hook",
                .signing_secret = "test",
                .events = {"*"}
            });
    const auto report = co_await partial.dispatch_report(acme, "event", "{}");
    expect.check(
        !report.complete() && report.matched == 2 && report.delivered == 1,
        "partial webhook delivery requires a retry");
}

auto check_tenant_object_storage(checklist& expect) -> cnetmod::task<void>
{
    const auto root = std::filesystem::temp_directory_path() / "cnetboot_saas_storage_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    storage::local_object_storage store{root};
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    const std::string_view payload = "hello tenant storage";
    const auto bytes = std::as_bytes(std::span{payload});

    const auto put = co_await store.put(acme, "docs/report.txt", bytes, "text/plain");
    expect.check(
        put.has_value() && put->size_bytes == payload.size() && put->tenant_id == "acme",
        "object storage writes tenant-scoped file atomically");

    const auto got = co_await store.get(acme, "docs/report.txt");
    expect.check(got.has_value() && got->size() == payload.size(), "owning tenant reads back exact bytes");

    const auto cross = co_await store.get(globex, "docs/report.txt");
    expect.check(
        !cross && cross.error() == error_code::request_not_found,
        "other tenant cannot read acme's object at same key");

    const auto traversal = co_await store.get(globex, "../acme/docs/report.txt");
    expect.check(
        !traversal && traversal.error() == error_code::request_invalid_argument,
        "path traversal key is rejected");

    expect.check(
        (co_await store.remove(acme, "docs/report.txt")).has_value(),
        "owning tenant can remove its object");
    std::filesystem::remove_all(root, ec);
}

auto check_tiered_cache_and_graceful_drain(checklist& expect, cnetmod::io_context& remote)
    -> cnetmod::task<void>
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    cache::tiered_cache<std::string> l1{2};
    int loads = 0;
    auto loader = [&]() -> cnetmod::task<std::optional<std::string>> {
        ++loads;
        co_return std::string{"value-1"};
    };

    const auto first = co_await l1.get_or_load(acme, "profile", std::chrono::seconds{30}, loader);
    const auto second = co_await l1.get_or_load(acme, "profile", std::chrono::seconds{30}, loader);
    const auto other_tenant = co_await l1.get_or_load(globex, "profile", std::chrono::seconds{30}, loader);
    expect.check(
        first == "value-1" && second == "value-1" && other_tenant == "value-1" && loads == 2,
        "tiered_cache isolates tenants and serves L1 hits without reloading");

    auto read = l1.cached(std::chrono::seconds{10}, [&](const auto&, const auto&) { return loader(); });
    co_await l1.invalidate(acme, "profile");
    expect.check(
        (co_await read(acme, "profile")) == "value-1" && (co_await read(acme, "profile")) == "value-1" &&
            loads == 3,
        "cached loader and invalidation");
    auto fail = []() -> cnetmod::task<std::optional<std::string>> {
        throw std::runtime_error("loader failed");
        co_return std::nullopt;
    };
    bool thrown = false;
    try
    {
        (void)co_await l1.get_or_load(acme, "fail", std::chrono::seconds{10}, fail);
    }
    catch (...)
    {
        thrown = true;
    }
    expect.check(thrown && (co_await read(acme, "fail")) == "value-1", "retry after loader failure");

    auto* io = cnetmod::io_context::current();
    cnetmod::channel<bool> started{1};
    cnetmod::channel<bool> release{1};
    cnetmod::channel<bool> completed{1};
    std::atomic_int calls{};
    auto slow = [&]() -> cnetmod::task<std::optional<std::string>> {
        if (++calls > 1)
            co_return "duplicate";
        started.close();
        (void)co_await release.receive();
        co_return "ready";
    };
    auto leader = [&]() -> cnetmod::task<void> {
        auto result = co_await l1.get_or_load(acme, "shared", std::chrono::seconds{10}, slow);
        (void)completed.try_send(result == "ready" && remote.running_in_this_thread());
    };
    cnetmod::spawn(remote, leader());
    (void)co_await started.receive();
    // Only a suspended follower allows this loop to release the loader.
    io->post([](void* ptr) { static_cast<cnetmod::channel<bool>*>(ptr)->close(); }, &release);
    auto result = co_await l1.get_or_load(acme, "shared", std::chrono::seconds{10}, slow);
    const bool affinity = io->running_in_this_thread();
    const auto loaded = co_await completed.receive();
    expect.check(
        affinity && loaded.value_or(false) && result == "ready" && calls == 1,
        "cache coalesces concurrent misses across two loops and resumes each caller on its own loop");

    // Same-loop followers receive the same exception. A retry starts a fresh load.
    int attempts = 0;
    auto failing = [&]() -> cnetmod::task<std::optional<std::string>> {
        ++attempts;
        cnetmod::channel<bool> resume{1};
        io->post([](void* ptr) { static_cast<cnetmod::channel<bool>*>(ptr)->close(); }, &resume);
        if (!(co_await resume.receive()))
            throw std::runtime_error("load cancelled");
        co_return std::nullopt;
    };
    auto attempt = [&]() -> cnetmod::task<bool> {
        try
        {
            (void)co_await l1.get_or_load(acme, "error", std::chrono::seconds{10}, failing);
        }
        catch (const std::runtime_error& error)
        {
            co_return std::string_view{error.what()} == "load cancelled";
        }
        co_return false;
    };
    const auto [a, b, c] = co_await cnetmod::when_all(attempt(), attempt(), attempt());
    const auto retry = co_await read(acme, "error");
    expect.check(
        a && b && c && attempts == 1 && retry == "value-1",
        "cache wakes all followers after a failed load and permits retry");

    // LRU eviction with capacity=2.
    co_await l1.put(acme, "k2", "v2", std::chrono::seconds{30});
    co_await l1.put(acme, "k3", "v3", std::chrono::seconds{30});
    expect.check(
        !(co_await l1.find(acme, "profile")).has_value() && (co_await l1.find(acme, "k3")) == "v3",
        "tiered_cache evicts least-recently-used entry");

    // Graceful drain tracker.
    saas::drain_tracker drain;
    auto g1 = drain.try_enter();
    expect.check(
        g1.has_value() && drain.in_flight() == 1,
        "drain_tracker accepts work before drain starts");
    drain.begin_drain();
    expect.check(!drain.try_enter().has_value(), "drain_tracker rejects new work once draining begins");
    expect.check(
        !(co_await drain.wait_drained(std::chrono::milliseconds{10})),
        "wait_drained times out while in-flight work remains");
    g1.reset();
    expect.check(
        drain.in_flight() == 0 && (co_await drain.wait_drained(std::chrono::milliseconds{50})),
        "wait_drained succeeds immediately once all guards release");

    saas::drain_tracker live;
    auto held = live.try_enter();
    live.begin_drain();
    io->post(
        [](void* ptr) { static_cast<std::optional<saas::drain_tracker::guard>*>(ptr)->reset(); },
        &held);
    const auto complete = co_await live.wait_drained(std::chrono::seconds{1});
    expect.check(
        complete && !held && io->running_in_this_thread(),
        "draining suspends so the same loop can release the last guard");
}

} // namespace

auto main() -> int
{
    checklist expect;
    auto io = cnetmod::make_io_context();
    auto remote = cnetmod::make_io_context();
    std::exception_ptr failure;
    auto run = [&]() -> cnetmod::task<void> {
        try
        {
            co_await check_api_keys_and_webhooks(expect);
            co_await check_tenant_object_storage(expect);
            co_await check_tiered_cache_and_graceful_drain(expect, *remote);
        }
        catch (...)
        {
            failure = std::current_exception();
        }
        io->stop();
    };
    cnetmod::spawn(*io, run());
    std::jthread worker{[&] { remote->run(); }};
    io->run();
    remote->stop();
    worker.join();
    if (failure)
        std::rethrow_exception(failure);
    return expect.report();
}
