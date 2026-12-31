
module cnetboot.framework.saas.async_job;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.graceful_drain;

namespace cnetboot::framework::saas {
namespace {

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::now_ms;

} // namespace

job_context::job_context(
    const tenant_scope& scope,
    std::function<void(int)> progress_cb,
    std::function<bool()> cancel_check) noexcept
    : scope_{&scope},
      progress_cb_{std::move(progress_cb)},
      cancel_check_{std::move(cancel_check)}
{}

auto job_context::scope() const noexcept -> const tenant_scope&
{
    return *scope_;
}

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
{}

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

    const auto now = now_ms();
    const auto job_id = std::format(
        "job-{}-{}",
        scope.tenant_id(),
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    auto state = std::make_shared<job_entry>();
    state->record = {
        .job_id = job_id,
        .tenant_id = std::string{scope.tenant_id()},
        .kind = std::move(kind),
        .status = job_status::running,
        .created_at_ms = now,
        .updated_at_ms = now,
    };
    state->updated = now;
    {
        co_await state_.lock();
        cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
        jobs_.emplace(job_id, state);
    }

    job_context ctx{
        scope,
        [state](int percent) {
            state->progress = percent;
            state->updated = now_ms();
        },
        [state] { return state->cancel_requested.load(); },
    };
    auto outcome = co_await work(ctx);

    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    auto& entry = *state;
    entry.record.progress_percent = entry.progress.load();
    entry.record.updated_at_ms = now_ms();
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
    -> cnetmod::task<std::expected<async_job_record, error_code>>
{
    co_await state_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end())
        co_return std::unexpected{error_code::request_not_found};
    if (!scope.is_system_admin() && it->second->record.tenant_id != scope.tenant_id())
        co_return std::unexpected{error_code::request_not_found};
    auto copy = it->second->record;
    if (copy.status == job_status::running)
    {
        copy.updated_at_ms = it->second->updated.load();
        copy.progress_percent = it->second->progress.load();
    }
    co_return copy;
}

auto async_job_runner::request_cancel(const tenant_scope& scope, std::string_view job_id)
    -> cnetmod::task<bool>
{
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end())
        co_return false;
    if (!scope.is_system_admin() && it->second->record.tenant_id != scope.tenant_id())
        co_return false;
    it->second->cancel_requested = true;
    co_return true;
}

} // namespace cnetboot::framework::saas
