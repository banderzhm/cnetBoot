import std;
import cnetmod.core.log;
import cnetmod.coro;
import cnetmod.protocol.http;
import cnetboot.bootstrap.kernel;
import cnetboot.bootstrap.static_application;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.sse_stream;
import cnetboot.framework.web.test_client;

namespace {

namespace boot = cnetboot::bootstrap;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

class dummy_base_module final : public boot::cnetboot_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override
    {
        return "dummy_base";
    }
};

class dummy_feature_module final : public boot::cnetboot_module
{
public:
    using dependencies = boot::type_list<dummy_base_module>;

    [[nodiscard]] auto name() const -> std::string_view override
    {
        return "dummy_feature";
    }
};

static_assert(
    boot::all_module_dependencies_satisfied_v<dummy_base_module, dummy_feature_module>,
    "satisfied compile-time dependency list must pass");
static_assert(
    !boot::all_module_dependencies_satisfied_v<dummy_feature_module>,
    "missing compile-time dependency must be rejected");

} // namespace

namespace cnetboot_overhead_bench_test {

struct ping_dto
{
    std::string id;
    std::string plan;
    bool ok{true};
};

} // namespace cnetboot_overhead_bench_test

auto main() -> int
{
    // 1. Verify compile-time static module catalog builds cleanly with kernel_bootstrap only.
    const auto catalog = boot::static_module_catalog<dummy_base_module, dummy_feature_module>::build();
    if (catalog.size() != 3 || catalog.front()->name() != "platform")
    {
        logger::error{"FAILED: static_module_catalog did not prepend platform_module"};
        return 1;
    }

    // 2. Benchmark lock-free COW tenant_capsule_store across 4 concurrent reader threads.
    auto store_ptr = std::make_shared<saas::tenant_capsule_store>();
    auto& store = *store_ptr;
    for (int i = 0; i < 64; ++i)
    {
        store.put(
            saas::tenant_capsule{
                .tenant_id = std::format("tenant-{}", i),
                .plan = "pro",
                .allow_thinking = true,
                .allow_fast_mode = true,
                .max_concurrent_streams = 16,
            });
    }

    constexpr int threads = 4;
    constexpr int iters_per_thread = 250'000;
    std::atomic<std::uint64_t> sink{0};

    const auto t0 = std::chrono::steady_clock::now();
    {
        std::vector<std::jthread> workers;
        workers.reserve(threads);
        for (int t = 0; t < threads; ++t)
        {
            workers.emplace_back([&, t]() {
                std::uint64_t local = 0;
                const auto key = std::format("tenant-{}", t % 8);
                for (int i = 0; i < iters_per_thread; ++i)
                {
                    const auto cap = store.find(key);
                    local += cap ? static_cast<std::uint64_t>(cap->max_concurrent_streams) : 0;
                }
                sink.fetch_add(local, std::memory_order_relaxed);
            });
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    const auto tenant_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    const double tenant_total_ops = static_cast<double>(threads) * iters_per_thread;
    const double tenant_ns_per_op = static_cast<double>(tenant_ns) / tenant_total_ops;
    const double tenant_mops = (tenant_total_ops * 1e3) /
        static_cast<double>(std::max<std::int64_t>(1, tenant_ns));

    // Verify immediate visibility of COW update & invalidation on the same thread.
    store.put(
        saas::tenant_capsule{.tenant_id = "tenant-0", .plan = "enterprise", .max_concurrent_streams = 99});
    if (const auto updated = store.find("tenant-0"); !updated || updated->plan != "enterprise")
    {
        logger::error{"FAILED: COW tenant_capsule_store update not immediately visible"};
        return 1;
    }
    store.invalidate("tenant-0");
    if (store.find("tenant-0") != nullptr)
    {
        logger::error{"FAILED: COW tenant_capsule_store invalidation did not clear entry"};
        return 1;
    }

    // Verify O(N) batch snapshot publication for 3,000 tenants (eliminates O(N^2) COW copy).
    std::vector<saas::tenant_capsule> bulk_3k;
    bulk_3k.reserve(3000);
    for (int i = 0; i < 3000; ++i)
    {
        bulk_3k.push_back(
            saas::tenant_capsule{
                .tenant_id = std::format("bulk-tenant-{}", i),
                .plan = "pro",
                .max_concurrent_streams = 8,
            });
    }
    bulk_3k.push_back(
        saas::tenant_capsule{
            .tenant_id = "default",
            .plan = "pro",
            .max_concurrent_streams = 8,
        });
    const auto base_ver = store.snapshot_version();
    const auto r0 = std::chrono::steady_clock::now();
    store.replace_all(std::move(bulk_3k), base_ver);
    const auto r1 = std::chrono::steady_clock::now();
    const double replace_3k_ms =
        static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(r1 - r0).count()) /
        1000.0;
    if (store.find("bulk-tenant-2999") == nullptr || store.find("tenant-1") != nullptr)
    {
        logger::error{"FAILED: replace_all did not atomically swap active tenant snapshot"};
        return 1;
    }

    // 3. Verify & benchmark fast streaming SSE delta encoder (reusable buffer hot path).
    const auto escaped = web::sse_delta_payload("hello \"world\"\nline\\2\t!");
    if (escaped != R"({"text":"hello \"world\"\nline\\2\t!"})")
    {
        logger::error{"FAILED: sse_delta_payload escaping mismatch: {}", escaped};
        return 1;
    }

    constexpr int sse_iters = 200'000;
    const std::string_view sample_chunk = "The quick brown fox jumps over the lazy dog.\n";
    std::size_t total_bytes = 0;
    std::string reusable_buf;
    reusable_buf.reserve(128);
    const auto s0 = std::chrono::steady_clock::now();
    for (int i = 0; i < sse_iters; ++i)
    {
        web::format_sse_delta_into(reusable_buf, sample_chunk);
        total_bytes += reusable_buf.size();
    }
    const auto s1 = std::chrono::steady_clock::now();
    const auto sse_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(s1 - s0).count();
    const double sse_ns_per_op = static_cast<double>(sse_ns) / static_cast<double>(sse_iters);
    const double sse_mops = (static_cast<double>(sse_iters) * 1e3) /
        static_cast<double>(std::max<std::int64_t>(1, sse_ns));

    // 4. Same-process HTTP dispatch benchmark: raw cnetmod::http::router vs cnetBoot api_router + DTO + tenant lookup.
    cnetmod::http::router raw_router;
    raw_router.get("/ping/:id", [](cnetmod::http::request_context& ctx) -> cnetmod::task<void> {
        const auto id = ctx.param("id");
        ctx.json(cnetmod::http::status::ok, std::format(R"({{"id":"{}","plan":"pro","ok":true}})", id));
        co_return;
    });

    cnetmod::http::router boot_router;
    web::api_router api{boot_router, nullptr, store_ptr};
    api.get(
        {
            .path = "/ping/:id",
            .summary = "Typed ping benchmark",
            .operation_id = "benchPing",
            .tag = "bench",
            .is_anonymous = true,
        },
        [](const saas::tenant_scope& scope, const cnetmod::http::request_context& ctx)
            -> cnetmod::task<web::typed_api_result<cnetboot_overhead_bench_test::ping_dto>> {
            co_return cnetboot_overhead_bench_test::ping_dto{
                .id = std::string{ctx.param("id")},
                .plan = scope.capsule().plan,
                .ok = true,
            };
        });

    web::test_client raw_client{raw_router};
    web::test_client boot_client{boot_router};
    boot_client.with_default_header("X-Tenant-Id", "bulk-tenant-42");

    constexpr int http_iters = 20'000;
    auto run_http_bench = [&](web::test_client& client) {
        std::vector<double> lat_us;
        lat_us.reserve(http_iters);
        // Warmup
        for (int i = 0; i < 500; ++i)
            (void)client.get("/ping/42");

        const auto h0 = std::chrono::steady_clock::now();
        for (int i = 0; i < http_iters; ++i)
        {
            const auto r_start = std::chrono::steady_clock::now();
            const auto resp = client.get("/ping/42");
            const auto r_end = std::chrono::steady_clock::now();
            if (resp.status != 200)
                throw std::runtime_error("unexpected HTTP status in bench");
            lat_us.push_back(
                static_cast<double>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(r_end - r_start).count()) /
                1000.0);
        }
        const auto h1 = std::chrono::steady_clock::now();
        const double total_s = static_cast<double>(
                                   std::chrono::duration_cast<std::chrono::nanoseconds>(h1 - h0).count()) /
            1e9;
        std::ranges::sort(lat_us);
        struct summary
        {
            double qps;
            double p50_us;
            double p99_us;
        };
        return summary{
            .qps = static_cast<double>(http_iters) / std::max(1e-9, total_s),
            .p50_us = lat_us[lat_us.size() / 2],
            .p99_us = lat_us[(lat_us.size() * 99) / 100],
        };
    };

    const auto raw_stats = run_http_bench(raw_client);
    const auto boot_stats = run_http_bench(boot_client);
    const double retention_pct = (boot_stats.qps / std::max(1.0, raw_stats.qps)) * 100.0;

    std::println(
        "[cnetboot-bench] tenant_capsule_store (4T COW read): {:.1f} ns/op ({:.2f} M ops/s, sink={})",
        tenant_ns_per_op,
        tenant_mops,
        sink.load());
    std::println(
        "[cnetboot-bench] tenant_capsule_store::replace_all fast-path (3,000 tenants): {:.3f} ms",
        replace_3k_ms);
    std::println(
        "[cnetboot-bench] format_sse_delta_into (reusable buf): {:.1f} ns/op ({:.2f} M chunks/s, bytes={})",
        sse_ns_per_op,
        sse_mops,
        total_bytes);
    std::println(
        "[cnetboot-bench] raw cnetmod::http::router    : {:.0f} req/s | P50={:.2f} us | P99={:.2f} us",
        raw_stats.qps,
        raw_stats.p50_us,
        raw_stats.p99_us);
    std::println(
        "[cnetboot-bench] cnetBoot api_router+DTO+COW  : {:.0f} req/s | P50={:.2f} us | P99={:.2f} us "
        "({:.1f}% of raw)",
        boot_stats.qps,
        boot_stats.p50_us,
        boot_stats.p99_us,
        retention_pct);
    return 0;
}
