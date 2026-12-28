import std;
import cnetmod.core.log;
import cnetboot.bootstrap.kernel;
import cnetboot.bootstrap.static_application;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.sse_stream;

namespace {

namespace boot = cnetboot::bootstrap;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

class dummy_base_module final : public boot::cnetboot_module
{
public:
    [[nodiscard]] auto name() const -> std::string_view override { return "dummy_base"; }
};

class dummy_feature_module final : public boot::cnetboot_module
{
public:
    using dependencies = boot::type_list<dummy_base_module>;

    [[nodiscard]] auto name() const -> std::string_view override { return "dummy_feature"; }
};

static_assert(boot::all_module_dependencies_satisfied_v<dummy_base_module, dummy_feature_module>,
    "satisfied compile-time dependency list must pass");
static_assert(!boot::all_module_dependencies_satisfied_v<dummy_feature_module>,
    "missing compile-time dependency must be rejected");

} // namespace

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
    saas::tenant_capsule_store store;
    for (int i = 0; i < 64; ++i)
    {
        store.put(saas::tenant_capsule{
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
            workers.emplace_back([&, t]()
            {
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
    const auto tenant_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    const double tenant_total_ops = static_cast<double>(threads) * iters_per_thread;
    const double tenant_ns_per_op = static_cast<double>(tenant_ns) / tenant_total_ops;
    const double tenant_mops = (tenant_total_ops * 1e3) / static_cast<double>(std::max<std::int64_t>(1, tenant_ns));

    // Verify immediate visibility of COW update & invalidation on the same thread.
    store.put(saas::tenant_capsule{.tenant_id = "tenant-0", .plan = "enterprise", .max_concurrent_streams = 99});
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
        bulk_3k.push_back(saas::tenant_capsule{
            .tenant_id = std::format("bulk-tenant-{}", i),
            .plan = "pro",
            .max_concurrent_streams = 8,
        });
    }
    const auto r0 = std::chrono::steady_clock::now();
    store.replace_all(std::move(bulk_3k));
    const auto r1 = std::chrono::steady_clock::now();
    const double replace_3k_ms =
        static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(r1 - r0).count()) / 1000.0;
    if (store.find("bulk-tenant-2999") == nullptr || store.find("tenant-1") != nullptr)
    {
        logger::error{"FAILED: replace_all did not atomically swap active tenant snapshot"};
        return 1;
    }

    // 3. Verify & benchmark fast streaming SSE delta encoder.
    const auto escaped = web::sse_delta_payload("hello \"world\"\nline\\2\t!");
    if (escaped != R"({"text":"hello \"world\"\nline\\2\t!"})")
    {
        logger::error{"FAILED: sse_delta_payload escaping mismatch: {}", escaped};
        return 1;
    }

    constexpr int sse_iters = 200'000;
    const std::string_view sample_chunk = "The quick brown fox jumps over the lazy dog.\n";
    std::size_t total_bytes = 0;
    const auto s0 = std::chrono::steady_clock::now();
    for (int i = 0; i < sse_iters; ++i)
    {
        auto out = web::sse_delta_payload(sample_chunk);
        total_bytes += out.size();
    }
    const auto s1 = std::chrono::steady_clock::now();
    const auto sse_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(s1 - s0).count();
    const double sse_ns_per_op = static_cast<double>(sse_ns) / static_cast<double>(sse_iters);
    const double sse_mops = (static_cast<double>(sse_iters) * 1e3) / static_cast<double>(std::max<std::int64_t>(1, sse_ns));

    std::println(
        "[cnetboot-bench] tenant_capsule_store (4T COW read): {:.1f} ns/op ({:.2f} M ops/s, sink={})",
        tenant_ns_per_op, tenant_mops, sink.load());
    std::println(
        "[cnetboot-bench] tenant_capsule_store::replace_all (3,000 tenants): {:.3f} ms",
        replace_3k_ms);
    std::println(
        "[cnetboot-bench] sse_delta_payload (fast JSON): {:.1f} ns/op ({:.2f} M chunks/s, bytes={})",
        sse_ns_per_op, sse_mops, total_bytes);
    return 0;
}
