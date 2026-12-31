/**
 * @brief Distributed periodic job scheduler guarded by distributed locks so
 *        guarded handlers can stop at checkpoints when ownership changes.
 */
export module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetmod.coro.cancel;
import cnetboot.framework.concurrency.distributed_lock;

export namespace cnetboot::framework::scheduler {

using job_handler_fn = std::function<cnetmod::task<std::expected<void, std::string>>()>;

using job_sleep_fn = std::function<cnetmod::task<bool>(std::chrono::milliseconds, cnetmod::cancel_token&)>;

using job_spawn_fn = std::function<std::expected<void, std::error_code>(
    std::string,
    std::function<cnetmod::task<std::expected<void, std::error_code>>(cnetmod::cancel_token&)>)>;

struct job_context
{
    std::string_view owner;
    std::stop_token cancellation;
    [[nodiscard]] auto cancelled() const noexcept -> bool
    {
        return cancellation.stop_requested();
    }
};

struct scheduled_job_definition
{
    std::string name;
    std::chrono::milliseconds interval{60000};
    std::chrono::milliseconds lock_ttl{55000};
    job_handler_fn handler;
    /// If true, run once immediately on scheduler start before waiting the first interval.
    bool run_immediately{false};
    bool local_only{false};
    std::function<cnetmod::task<std::expected<void, std::string>>(job_context)> guarded_handler;
};

struct job_execution_stats
{
    std::string name;
    std::uint64_t runs{0};
    std::uint64_t failures{0};
    std::uint64_t lease_losses{0};
    std::uint64_t skipped_locked{0};
    std::int64_t last_duration_ms{0};
    std::string last_error;
    std::chrono::milliseconds interval{60000};
    bool scheduled{false};
    bool stalled{false};
};

enum class job_run_outcome
{
    executed,
    skipped_locked,
    failed,
};

class distributed_job_scheduler : public std::enable_shared_from_this<distributed_job_scheduler>
{
public:
    explicit distributed_job_scheduler(
        std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks) noexcept;

    [[nodiscard]] auto register_job(scheduled_job_definition job) -> std::expected<void, std::string>;

    [[nodiscard]] auto run_once(std::string_view job_name)
        -> cnetmod::task<std::expected<job_run_outcome, std::string>>;

    /// Starts automatic periodic execution for every registered job using the
    /// host's managed task spawner and cancellable sleep function. Any job
    /// registered after start_all() is also started automatically.
    [[nodiscard]] auto start_all(job_spawn_fn spawner, job_sleep_fn sleeper)
        -> std::expected<std::size_t, std::error_code>;

    // Invalidate this generation before host-owned workers are cancelled.
    void stop() noexcept;
    [[nodiscard]] auto is_started() const noexcept -> bool;

    /// Returns true if any registered job is overdue (never executed or
    /// silent for more than max(2 * interval, interval + lock_ttl)) since
    /// scheduler startup.
    [[nodiscard]] auto has_stalled_jobs() const -> bool;

    [[nodiscard]] auto stats() const -> std::vector<job_execution_stats>;

private:
    [[nodiscard]] auto execute(std::string job_name, std::stop_token shutdown)
        -> cnetmod::task<std::expected<job_run_outcome, std::string>>;
    using clock = std::chrono::steady_clock;
    struct execution
    {
        job_execution_stats stats;
        clock::time_point last_attempt{};
    };
    struct job_entry
    {
        scheduled_job_definition def;
        concurrency::published_state<execution> progress;
    };
    struct host
    {
        job_spawn_fn spawn;
        job_sleep_fn sleep;
        std::shared_ptr<std::atomic_bool> live{std::make_shared<std::atomic_bool>(true)};
    };
    struct registry
    {
        std::unordered_map<std::string, std::shared_ptr<job_entry>> jobs;
        std::unordered_map<std::string, clock::time_point> scheduled;
        std::shared_ptr<const host> runtime;
        bool starting{};
    };

    [[nodiscard]] auto spawn_job_loop(const host& runtime, const scheduled_job_definition& job)
        -> std::expected<void, std::error_code>;
    [[nodiscard]] static auto is_entry_stalled(
        const registry&,
        const scheduled_job_definition&,
        const execution&,
        clock::time_point now) noexcept -> bool;
    void detach(const std::shared_ptr<const host>& runtime);

    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks_;
    concurrency::published_state<registry> registry_;
};

} // namespace cnetboot::framework::scheduler
