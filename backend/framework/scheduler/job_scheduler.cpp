module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetboot.framework.concurrency.lease_renewal;
import cnetmod.coro.task;
import cnetboot.framework.concurrency.distributed_lock;

namespace cnetboot::framework::scheduler {

distributed_job_scheduler::distributed_job_scheduler(
    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager>
        locks) noexcept
    : locks_{std::move(locks)}
{
}

auto distributed_job_scheduler::register_job(scheduled_job_definition job)
    -> std::expected<void, std::string>
{
    if (job.name.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected{"job name must not be empty"};
    if (!job.handler)
        return std::unexpected{std::format("job '{}' must provide a handler", job.name)};
    if (job.interval.count() <= 0 || job.lock_ttl.count() <= 0)
        return std::unexpected{std::format("job '{}' interval and lock_ttl must be > 0", job.name)};

    std::scoped_lock guard{mutex_};
    if (jobs_.contains(job.name))
        return std::unexpected{std::format("duplicate job name '{}'", job.name)};

    auto entry = std::make_shared<job_entry>();
    entry->stats.name = job.name;
    entry->def = std::move(job);
    jobs_.emplace(entry->stats.name, std::move(entry));
    return {};
}

auto distributed_job_scheduler::run_once(std::string_view job_name)
    -> cnetmod::task<std::expected<job_run_outcome, std::string>>
{
    std::shared_ptr<job_entry> entry;
    {
        std::scoped_lock guard{mutex_};
        const auto it = jobs_.find(std::string{job_name});
        if (it == jobs_.end())
            co_return std::unexpected{std::format("unknown job '{}'", job_name)};
        entry = it->second;
    }

    std::optional<cnetboot::framework::concurrency::lock_lease> lease;
    if (locks_)
    {
        auto acquired = co_await locks_->try_lock(
            std::format("job:{}", entry->def.name),
            {.ttl = entry->def.lock_ttl, .max_attempts = 1});
        if (!acquired)
            co_return std::unexpected{acquired.error()};
        if (!acquired->has_value())
        {
            std::scoped_lock guard{mutex_};
            ++entry->stats.skipped_locked;
            co_return job_run_outcome::skipped_locked;
        }
        lease = std::move(**acquired);
    }

    const auto started = std::chrono::steady_clock::now();
    std::expected<void, std::string> result;
    try
    {
        if (lease)
        {
            bool lost = false;
            auto renew = [&]() -> cnetmod::task<bool> {
                auto extended = co_await lease->extend(entry->def.lock_ttl);
                co_return extended && *extended;
            };
            result = co_await concurrency::with_renewal(entry->def.lock_ttl,
                entry->def.handler, renew, lost);
            if (lost) result = std::unexpected{std::string{"job lease renewal failed"}};
        }
        else result = co_await entry->def.handler();
    }
    catch (const std::exception& ex)
    {
        result = std::unexpected{std::string{ex.what()}};
    }
    catch (...)
    {
        result = std::unexpected{std::string{"unknown job exception"}};
    }

    if (lease)
    {
        auto released = co_await lease->release();
        if ((!released || !*released) && result)
            result = std::unexpected{std::string{"job lease lost before release"}};
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();

    std::scoped_lock guard{mutex_};
    ++entry->stats.runs;
    entry->stats.last_duration_ms = elapsed_ms;
    if (result)
    {
        entry->stats.last_error.clear();
        co_return job_run_outcome::executed;
    }
    ++entry->stats.failures;
    entry->stats.last_error = result.error();
    co_return job_run_outcome::failed;
}

auto distributed_job_scheduler::stats() const -> std::vector<job_execution_stats>
{
    std::scoped_lock guard{mutex_};
    std::vector<job_execution_stats> out;
    out.reserve(jobs_.size());
    for (const auto& [_, entry] : jobs_)
        out.push_back(entry->stats);
    std::ranges::sort(out, {}, &job_execution_stats::name);
    return out;
}

} // namespace cnetboot::framework::scheduler
