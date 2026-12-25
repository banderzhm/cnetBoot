
module cnetboot.framework.saas.async_job;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.graceful_drain;

namespace cnetboot::framework::saas {
namespace {

using error_code = cnetboot::framework::error::error_code;

[[nodiscard]] auto now_ms_clock() noexcept -> std::int64_t
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

job_context::job_context(const tenant_scope& scope, std::function<void(int)> progress_cb,
    std::function<bool()> cancel_check) noexcept
    : scope_{&scope},
      progress_cb_{std::move(progress_cb)},
      cancel_check_{std::move(cancel_check)}
{
}

auto job_context::scope() const noexcept -> const tenant_scope& { return *scope_; }

void job_context::report_progress(int percent) const
{
    if (progress_cb_)
        progress_cb_(std::clamp(percent, 0, 100));
}

auto job_context::cancelled() const -> bool
{
    return cancel_check_ ? cancel_check_() : false;
}

async_job_runner::async_job_runner(drain_tracker* drain) noexcept
    : drain_{drain}
{
}

auto async_job_runner::run(const tenant_scope& scope, std::string kind, job_work_fn work)
    -> cnetmod::task<std::expected<async_job_record, error_code>>
{
    std::optional<drain_tracker::guard> drain_guard;
    if (drain_ != nullptr)
    {
        drain_guard = drain_->try_enter();
        if (!drain_guard)
            co_return std::unexpected{error_code::upstream_unavailable};
    }

    const auto now = now_ms_clock();
    const auto job_id = std::format("job-{}-{}", scope.tenant_id(),
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    {
        std::unique_lock lock{mutex_};
        jobs_.emplace(job_id, job_entry{
            .record = async_job_record{
                .job_id = job_id,
                .tenant_id = std::string{scope.tenant_id()},
                .kind = std::move(kind),
                .status = job_status::running,
                .progress_percent = 0,
                .created_at_ms = now,
                .updated_at_ms = now,
            },
        });
    }

    job_context ctx{
        scope,
        [this, job_id](int percent)
        {
            std::unique_lock lock{mutex_};
            if (const auto it = jobs_.find(job_id); it != jobs_.end())
            {
                it->second.record.progress_percent = percent;
                it->second.record.updated_at_ms = now_ms_clock();
            }
        },
        [this, job_id]() -> bool
        {
            std::shared_lock lock{mutex_};
            const auto it = jobs_.find(job_id);
            return it != jobs_.end() && it->second.cancel_requested;
        },
    };

    auto outcome = co_await work(ctx);

    std::unique_lock lock{mutex_};
    auto& entry = jobs_.at(job_id);
    entry.record.updated_at_ms = now_ms_clock();
    if (entry.cancel_requested)
    {
        entry.record.status = job_status::cancelled;
    }
    else if (outcome)
    {
        entry.record.status = job_status::completed;
        entry.record.progress_percent = 100;
        entry.record.result_object_key = std::move(*outcome);
    }
    else
    {
        entry.record.status = job_status::failed;
        entry.record.error_message = std::move(outcome.error());
    }
    co_return entry.record;
}

auto async_job_runner::find(const tenant_scope& scope, std::string_view job_id) const
    -> std::expected<async_job_record, error_code>
{
    std::shared_lock lock{mutex_};
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end())
        return std::unexpected{error_code::request_not_found};
    if (!scope.is_system_admin() && it->second.record.tenant_id != scope.tenant_id())
        return std::unexpected{error_code::request_not_found};
    return it->second.record;
}

auto async_job_runner::request_cancel(const tenant_scope& scope, std::string_view job_id)
    -> bool
{
    std::unique_lock lock{mutex_};
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end())
        return false;
    if (!scope.is_system_admin() && it->second.record.tenant_id != scope.tenant_id())
        return false;
    it->second.cancel_requested = true;
    return true;
}

} // namespace cnetboot::framework::saas
