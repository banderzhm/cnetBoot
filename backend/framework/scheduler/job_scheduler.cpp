module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetboot.framework.concurrency.lease_renewal;
import cnetmod.coro.task;
import cnetmod.coro.cancel;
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
    entry->stats.interval = job.interval;
    entry->def = std::move(job);
    const auto name = entry->stats.name;
    jobs_.emplace(name, entry);

    if (started_)
    {
        if (const auto spawned = spawn_job_loop_locked(entry); !spawned)
        {
            jobs_.erase(name);
            return std::unexpected{
                std::format("failed to start job '{}': {}", name, spawned.error().message())};
        }
    }
    return {};
}

auto distributed_job_scheduler::spawn_job_loop_locked(
    const std::shared_ptr<job_entry>& entry) -> std::expected<void, std::error_code>
{
    if (entry->stats.scheduled)
        return {};
    if (!spawner_ || !sleeper_)
        return std::unexpected{std::make_error_code(std::errc::invalid_argument)};

    auto weak_self = weak_from_this();
    auto job_name = entry->def.name;
    const auto interval = entry->def.interval;
    const bool run_immediately = entry->def.run_immediately;
    auto sleeper = sleeper_;

    auto res = spawner_(
        std::format("cnetboot-job-{}", job_name),
        [weak_self = std::move(weak_self), job_name = std::move(job_name),
         interval, run_immediately, sleeper = std::move(sleeper)]
        (cnetmod::cancel_token& token) -> cnetmod::task<std::expected<void, std::error_code>>
        {
            bool first_tick = true;
            while (!token.is_cancelled())
            {
                if (!first_tick || !run_immediately)
                {
                    if (!co_await sleeper(interval, token))
                        break;
                }
                first_tick = false;
                if (token.is_cancelled())
                    break;
                auto self = weak_self.lock();
                if (!self)
                    break;
                (void)co_await self->run_once(job_name);
            }
            co_return std::expected<void, std::error_code>{};
        });
    if (!res)
        return std::unexpected{res.error()};
    entry->stats.scheduled = true;
    entry->started_at = std::chrono::steady_clock::now();
    return {};
}

auto distributed_job_scheduler::start_all(job_spawn_fn spawner, job_sleep_fn sleeper)
    -> std::expected<std::size_t, std::error_code>
{
    if (!spawner || !sleeper)
        return std::unexpected{std::make_error_code(std::errc::invalid_argument)};

    std::scoped_lock guard{mutex_};
    spawner_ = std::move(spawner);
    sleeper_ = std::move(sleeper);
    started_ = true;

    std::size_t started_count = 0;
    for (auto& [_, entry] : jobs_)
    {
        if (entry->stats.scheduled)
            continue;
        if (const auto spawned = spawn_job_loop_locked(entry); !spawned)
            return std::unexpected{spawned.error()};
        ++started_count;
    }
    return started_count;
}

auto distributed_job_scheduler::is_started() const noexcept -> bool
{
    std::scoped_lock guard{mutex_};
    return started_;
}

auto distributed_job_scheduler::is_entry_stalled(
    const job_entry& entry,
    bool scheduler_started,
    std::chrono::steady_clock::time_point now) noexcept -> bool
{
    if (!scheduler_started)
        return false;
    if (!entry.stats.scheduled)
        return true;
    const auto threshold = std::max(
        entry.def.interval * 2,
        entry.def.interval + entry.def.lock_ttl);
    const auto ref = entry.last_attempt_at.value_or(entry.started_at);
    return (now - ref) > threshold;
}

auto distributed_job_scheduler::has_stalled_jobs() const -> bool
{
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    if (!started_)
        return false;
    for (const auto& [_, entry] : jobs_)
    {
        if (is_entry_stalled(*entry, started_, now))
            return true;
    }
    return false;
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

    const auto attempt_time = std::chrono::steady_clock::now();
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
            entry->last_attempt_at = attempt_time;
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
    entry->last_attempt_at = attempt_time;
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
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    std::vector<job_execution_stats> out;
    out.reserve(jobs_.size());
    for (const auto& [_, entry] : jobs_)
    {
        auto copy = entry->stats;
        copy.stalled = is_entry_stalled(*entry, started_, now);
        out.push_back(std::move(copy));
    }
    std::ranges::sort(out, {}, &job_execution_stats::name);
    return out;
}

} // namespace cnetboot::framework::scheduler
