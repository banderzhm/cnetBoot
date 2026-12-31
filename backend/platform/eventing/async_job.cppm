
export module cnetboot.framework.saas.async_job;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.graceful_drain;

export namespace cnetboot::framework::saas {

enum class job_status
{
    pending,
    running,
    completed,
    failed,
    cancelled,
};

[[nodiscard]] constexpr auto to_string(job_status status) noexcept -> std::string_view
{
    switch (status)
    {
        case job_status::pending:
            return "pending";
        case job_status::running:
            return "running";
        case job_status::completed:
            return "completed";
        case job_status::failed:
            return "failed";
        case job_status::cancelled:
            return "cancelled";
    }
    return "pending";
}

struct async_job_record
{
    std::string job_id;
    std::string tenant_id;
    std::string kind;
    job_status status{job_status::pending};
    int progress_percent{0};
    std::string result_object_key;
    std::string error_message;
    std::int64_t created_at_ms{};
    std::int64_t updated_at_ms{};
};

class job_context
{
public:
    job_context(
        const tenant_scope& scope,
        std::function<void(int)> progress_cb,
        std::function<bool()> cancel_check) noexcept;

    [[nodiscard]] auto scope() const noexcept -> const tenant_scope&;
    void report_progress(int percent) const;
    [[nodiscard]] auto cancelled() const -> bool;

private:
    const tenant_scope* scope_;
    std::function<void(int)> progress_cb_;
    std::function<bool()> cancel_check_;
};

using job_work_fn =
    std::function<cnetmod::task<std::expected<std::string, std::string>>(const job_context&)>;

/**
 * @brief Tenant-isolated async batch job runner with progress tracking,
 *        cancellation, and graceful drain integration.
 */
class async_job_runner
{
public:
    explicit async_job_runner(drain_tracker* drain = nullptr) noexcept;

    [[nodiscard]] auto run(const tenant_scope& scope, std::string kind, job_work_fn work)
        -> cnetmod::task<std::expected<async_job_record, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto find(const tenant_scope& scope, std::string_view job_id) const
        -> cnetmod::task<std::expected<async_job_record, cnetboot::framework::error::error_code>>;

    auto request_cancel(const tenant_scope& scope, std::string_view job_id) -> cnetmod::task<bool>;

private:
    struct job_entry
    {
        async_job_record record;
        std::atomic_bool cancel_requested{};
        std::atomic_int progress{};
        std::atomic_int64_t updated{};
    };

    drain_tracker* drain_{nullptr};
    mutable cnetmod::async_shared_mutex state_;
    std::map<std::string, std::shared_ptr<job_entry>, std::less<>> jobs_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::framework::saas
