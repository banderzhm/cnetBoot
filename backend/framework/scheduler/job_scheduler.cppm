/**
 * @brief Distributed periodic job scheduler guarded by distributed locks so
 *        multi-instance deployments never double-execute scheduled work.
 */
export module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetmod.coro.task;
import cnetboot.framework.concurrency.distributed_lock;

export namespace cnetboot::framework::scheduler {

using job_handler_fn =
    std::function<cnetmod::task<std::expected<void, std::string>>()>;

struct scheduled_job_definition
{
    std::string name;
    std::chrono::milliseconds interval{60000};
    std::chrono::milliseconds lock_ttl{55000};
    job_handler_fn handler;
};

struct job_execution_stats
{
    std::string name;
    std::uint64_t runs{0};
    std::uint64_t failures{0};
    std::uint64_t skipped_locked{0};
    std::int64_t last_duration_ms{0};
    std::string last_error;
};

enum class job_run_outcome
{
    executed,
    skipped_locked,
    failed,
};

class distributed_job_scheduler
{
public:
    explicit distributed_job_scheduler(
        std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager>
            locks) noexcept;

    [[nodiscard]] auto register_job(scheduled_job_definition job)
        -> std::expected<void, std::string>;

    [[nodiscard]] auto run_once(std::string_view job_name)
        -> cnetmod::task<std::expected<job_run_outcome, std::string>>;

    [[nodiscard]] auto stats() const -> std::vector<job_execution_stats>;

private:
    struct job_entry
    {
        scheduled_job_definition def;
        job_execution_stats stats;
    };

    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<job_entry>> jobs_;
};

} // namespace cnetboot::framework::scheduler
