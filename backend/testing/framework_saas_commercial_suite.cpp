import std;
import cnetmod.coro.task;
import cnetmod.coro.spawn;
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
        std::println("framework_saas_commercial_suite: {} checks, {} failures",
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
        saas::tenant_capsule{.tenant_id = std::move(tenant_id), .plan = "pro"});
    return *saas::tenant_scope_issuer::issue(std::move(cap));
}

void check_api_keys_and_webhooks(checklist& expect)
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    tenant_mod::api_key_store keys;
    const auto issued = keys.issue(acme, "prod-sdk", {"chat:write", "models:read"}, 60'000);
    expect.check(issued.plaintext.starts_with("cnb_live_") &&
            issued.record.tenant_id == "acme" &&
            issued.record.has_scope("chat:write") &&
            !issued.record.has_scope("admin:all"),
        "issued API key has expected prefix, tenant binding, and scopes");

    const auto authed = keys.authenticate(issued.plaintext, issued.record.created_at_ms + 1000);
    expect.check(authed.has_value() && authed->key_id == issued.record.key_id,
        "valid API key authenticates cleanly");

    const auto expired = keys.authenticate(issued.plaintext, issued.record.expires_at_ms + 1);
    expect.check(!expired && expired.error() == error_code::auth_token_expired,
        "expired API key is rejected");

    expect.check(!keys.revoke(globex, issued.record.key_id),
        "another tenant cannot revoke acme's API key");
    expect.check(keys.revoke(acme, issued.record.key_id),
        "owning tenant can revoke its own API key");
    expect.check(!keys.authenticate(issued.plaintext).has_value(),
        "revoked API key no longer authenticates");

    // Signed webhook dispatch with strict tenant isolation.
    std::vector<tenant_mod::webhook_delivery> deliveries;
    tenant_mod::webhook_dispatcher dispatcher{
        [&deliveries](const tenant_mod::webhook_delivery& delivery) -> cnetmod::task<bool>
        {
            deliveries.push_back(delivery);
            co_return true;
        }};
    dispatcher.register_subscription(acme, tenant_mod::webhook_subscription{
        .subscription_id = "sub-1",
        .endpoint_url = "https://acme.example/hook",
        .signing_secret = "whsec_test_secret_123",
        .events = {"ai.usage.settled"},
    });
    dispatcher.register_subscription(globex, tenant_mod::webhook_subscription{
        .subscription_id = "sub-2",
        .endpoint_url = "https://globex.example/hook",
        .signing_secret = "whsec_other",
        .events = {"*"},
    });

    const auto count = cnetmod::sync_wait(
        dispatcher.dispatch(acme, "ai.usage.settled", R"({"amount":42})"));
    expect.check(count == 1 && deliveries.size() == 1 &&
            deliveries[0].tenant_id == "acme" &&
            deliveries[0].signature.starts_with("v1="),
        "webhook dispatches only to matching tenant and event");
    expect.check(tenant_mod::verify_webhook_signature("whsec_test_secret_123",
            deliveries[0].timestamp_sec, deliveries[0].payload, deliveries[0].signature),
        "HMAC-SHA256 webhook signature verifies");
    expect.check(!tenant_mod::verify_webhook_signature("whsec_wrong",
            deliveries[0].timestamp_sec, deliveries[0].payload, deliveries[0].signature),
        "wrong secret fails HMAC-SHA256 verification");

    tenant_mod::webhook_dispatcher partial{
        [](const tenant_mod::webhook_delivery& delivery) -> cnetmod::task<bool>
        {
            co_return delivery.subscription_id == "ok";
        }};
    const auto none = cnetmod::sync_wait(partial.dispatch_report(acme, "event", "{}"));
    expect.check(none.complete() && none.matched == 0, "no subscription requires no retry");
    for (const auto id : {"ok", "failed"})
        partial.register_subscription(acme, tenant_mod::webhook_subscription{
            .subscription_id = id, .endpoint_url = "https://example.org/hook",
            .signing_secret = "test", .events = {"*"}});
    const auto report = cnetmod::sync_wait(partial.dispatch_report(acme, "event", "{}"));
    expect.check(!report.complete() && report.matched == 2 && report.delivered == 1,
        "partial webhook delivery requires a retry");
}

void check_tenant_object_storage(checklist& expect)
{
    const auto root = std::filesystem::temp_directory_path() / "cnetboot_saas_storage_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    storage::local_object_storage store{root};
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    const std::string_view payload = "hello tenant storage";
    const auto bytes = std::as_bytes(std::span{payload});

    const auto put = cnetmod::sync_wait(store.put(acme, "docs/report.txt", bytes, "text/plain"));
    expect.check(put.has_value() && put->size_bytes == payload.size() && put->tenant_id == "acme",
        "object storage writes tenant-scoped file atomically");

    const auto got = cnetmod::sync_wait(store.get(acme, "docs/report.txt"));
    expect.check(got.has_value() && got->size() == payload.size(),
        "owning tenant reads back exact bytes");

    const auto cross = cnetmod::sync_wait(store.get(globex, "docs/report.txt"));
    expect.check(!cross && cross.error() == error_code::request_not_found,
        "other tenant cannot read acme's object at same key");

    const auto traversal = cnetmod::sync_wait(store.get(globex, "../acme/docs/report.txt"));
    expect.check(!traversal && traversal.error() == error_code::request_invalid_argument,
        "path traversal key is rejected");

    expect.check(cnetmod::sync_wait(store.remove(acme, "docs/report.txt")).has_value(),
        "owning tenant can remove its object");
    std::filesystem::remove_all(root, ec);
}

void check_tiered_cache_and_graceful_drain(checklist& expect)
{
    const auto acme = make_scope("acme");
    const auto globex = make_scope("globex");

    cache::tiered_cache<std::string> l1{2};
    int loads = 0;
    auto loader = [&]() -> cnetmod::task<std::optional<std::string>>
    {
        ++loads;
        co_return std::string{"value-1"};
    };

    const auto first = cnetmod::sync_wait(
        l1.get_or_load(acme, "profile", std::chrono::seconds{30}, loader));
    const auto second = cnetmod::sync_wait(
        l1.get_or_load(acme, "profile", std::chrono::seconds{30}, loader));
    const auto other_tenant = cnetmod::sync_wait(
        l1.get_or_load(globex, "profile", std::chrono::seconds{30}, loader));
    expect.check(first == "value-1" && second == "value-1" && other_tenant == "value-1" &&
            loads == 2,
        "tiered_cache isolates tenants and serves L1 hits without reloading");

    auto read = l1.cached(std::chrono::seconds{10}, [&](const auto&, const auto&) { return loader(); });
    l1.invalidate(acme, "profile");
    expect.check(cnetmod::sync_wait(read(acme, "profile")) == "value-1" &&
        cnetmod::sync_wait(read(acme, "profile")) == "value-1" && loads == 3, "cached loader and invalidation");
    auto fail = []() -> cnetmod::task<std::optional<std::string>> {
        throw std::runtime_error("loader failed");
        co_return std::nullopt;
    };
    bool thrown = false;
    try { (void)cnetmod::sync_wait(l1.get_or_load(acme, "fail", std::chrono::seconds{10}, fail)); }
    catch (...) { thrown = true; }
    expect.check(thrown && cnetmod::sync_wait(read(acme, "fail")) == "value-1", "retry after loader failure");

    std::latch entered{1};
    std::atomic_int calls{};
    auto slow = [&]() -> cnetmod::task<std::optional<std::string>> {
        ++calls;
        entered.count_down();
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
        co_return "same";
    };
    auto fetch = [&]() -> cnetmod::task<bool> {
        auto thread = std::this_thread::get_id();
        auto value = co_await l1.get_or_load(acme, "shared", std::chrono::seconds{10}, slow);
        co_return value == "same" && thread == std::this_thread::get_id();
    };
    std::jthread leader([&] { (void)cnetmod::sync_wait(fetch()); });
    entered.wait();
    expect.check(cnetmod::sync_wait(fetch()) && calls == 1, "cache continuation affinity and singleflight");
    leader.join();

    // An event-loop follower must yield while waiting, then resume on
    // that same loop. The leader is released by a queued loop callback.
    auto io = cnetmod::make_io_context();
    std::latch loading{1};
    std::atomic_bool release{false};
    std::atomic_int reads{};
    auto blocking = [&]() -> cnetmod::task<std::optional<std::string>> {
        ++reads;
        loading.count_down();
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        while (!release && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        co_return "ready";
    };
    std::jthread worker([&] {
        (void)cnetmod::sync_wait(l1.get_or_load(acme, "loop", std::chrono::seconds{10}, blocking));
    });
    loading.wait();
    bool affinity = false;
    auto follower = [&]() -> cnetmod::task<void> {
        auto origin = std::this_thread::get_id();
        io->post([](void* p) { static_cast<std::atomic_bool*>(p)->store(true); }, &release);
        auto result = co_await l1.get_or_load(acme, "loop", std::chrono::seconds{10}, blocking);
        affinity = release && reads == 1 && result == "ready" &&
            std::this_thread::get_id() == origin && io->running_in_this_thread();
        io->stop();
    };
    cnetmod::spawn(*io, follower());
    io->run();
    worker.join();
    expect.check(affinity, "cache follower yields and resumes on its origin loop");

    // LRU eviction with capacity=2.
    l1.put(acme, "k2", "v2", std::chrono::seconds{30});
    l1.put(acme, "k3", "v3", std::chrono::seconds{30});
    expect.check(!l1.find(acme, "profile").has_value() && l1.find(acme, "k3") == "v3",
        "tiered_cache evicts least-recently-used entry");

    // Graceful drain tracker.
    saas::drain_tracker drain;
    auto g1 = drain.try_enter();
    expect.check(g1.has_value() && drain.in_flight() == 1,
        "drain_tracker accepts work before drain starts");
    drain.begin_drain();
    expect.check(!drain.try_enter().has_value(),
        "drain_tracker rejects new work once draining begins");
    expect.check(!drain.wait_drained(std::chrono::milliseconds{10}),
        "wait_drained times out while in-flight work remains");
    g1.reset();
    expect.check(drain.in_flight() == 0 && drain.wait_drained(std::chrono::milliseconds{50}),
        "wait_drained succeeds immediately once all guards release");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_api_keys_and_webhooks(expect);
    check_tenant_object_storage(expect);
    check_tiered_cache_and_graceful_drain(expect);
    return expect.report();
}
