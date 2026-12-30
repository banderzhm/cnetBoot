module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetmod.core.log;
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
    if (job.name.find_first_of("\\\"\r\n") != std::string::npos)
        return std::unexpected{"invalid job metric label"};
    if (bool(job.handler) == bool(job.guarded_handler))
        return std::unexpected{std::format("job '{}' must provide exactly one handler", job.name)};
    if (job.interval.count() <= 0 || job.lock_ttl.count() <= 0)
        return std::unexpected{std::format("job '{}' interval and lock_ttl must be > 0", job.name)};

    std::unique_lock guard{mutex_};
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
        if (const auto spawned = spawn_job_loop(guard, entry); !spawned)
        {
            jobs_.erase(name);
            return std::unexpected{
                std::format("failed to start job '{}': {}", name, spawned.error().message())};
        }
    }
    return {};
}

auto distributed_job_scheduler::spawn_job_loop(
    std::unique_lock<std::mutex>& guard, const std::shared_ptr<job_entry>& entry) -> std::expected<void, std::error_code>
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

    const auto task_name = std::format("cnetboot-job-{}", job_name);
    auto spawn = spawner_;
    auto epoch = generation_;
    auto loop =
        [weak_self = std::move(weak_self), job_name = std::move(job_name),
         interval, run_immediately, sleeper = std::move(sleeper), generation = generation_]
        (cnetmod::cancel_token& token) -> cnetmod::task<std::expected<void, std::error_code>>
        {
            bool first_tick = true;
            while (!token.is_cancelled() && generation->load())
            {
                if (!first_tick || !run_immediately)
                {
                    if (!co_await sleeper(interval, token))
                        break;
                }
                first_tick = false;
                if (token.is_cancelled() || !generation->load())
                    break;
                auto self = weak_self.lock();
                if (!self)
                    break;
                auto run = co_await self->execute(job_name, token.child_stop_token());
                if (!run)
                    logger::warn{"job {} failed: {}", job_name, run.error()};

            }
            co_return std::expected<void, std::error_code>{};
        };
    // A host can call stats() or dispatch a job synchronously from its callback.
    guard.unlock();
    std::expected<void, std::error_code> res;
    try { res = spawn(task_name, std::move(loop)); }
    catch (...) { res = std::unexpected{std::make_error_code(std::errc::io_error)}; }
    guard.lock();
    if (epoch != generation_ || !epoch->load())
        return std::unexpected{std::make_error_code(std::errc::operation_canceled)};
    if (!res)
        return std::unexpected{res.error()};
    entry->stats.scheduled = true;
    entry->started_at = std::chrono::steady_clock::now();
    return {};
}

auto distributed_job_scheduler::start_all(job_spawn_fn spawner, job_sleep_fn sleeper)
    -> std::expected<std::size_t, std::error_code>
{
    if (!spawner || !sleeper || weak_from_this().expired())
        return std::unexpected{std::make_error_code(std::errc::invalid_argument)};

    std::unique_lock guard{mutex_};
    if (starting_) return std::unexpected{std::make_error_code(std::errc::operation_in_progress)};
    if (started_) return 0U;
    starting_ = true;
    generation_ = std::make_shared<std::atomic<bool>>(true);
    spawner_ = std::move(spawner);
    sleeper_ = std::move(sleeper);
    std::size_t started_count = 0;
    for (;;)
    {
        auto it = std::ranges::find_if(jobs_, [](const auto& item) { return !item.second->stats.scheduled; });
        if (it == jobs_.end()) break;
        auto entry = it->second;
        if (const auto spawned = spawn_job_loop(guard, entry); !spawned)
        {
            generation_->store(false);
            starting_ = false;
            for (auto& pair : jobs_) pair.second->stats.scheduled = false;
            spawner_ = {};
            sleeper_ = {};
            return std::unexpected{spawned.error()};
        }
        ++started_count;
    }
    starting_ = false;
    started_ = true;
    return started_count;
}

void distributed_job_scheduler::stop() noexcept
{
    std::scoped_lock guard{mutex_};
    if (generation_) generation_->store(false);
    started_ = false;
    for (auto& pair : jobs_)
    {
        pair.second->stats.scheduled = false;
        pair.second->last_attempt_at.reset();
    }
    spawner_ = {};
    sleeper_ = {};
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
    return execute(std::string{job_name}, {});
}

auto distributed_job_scheduler::execute(std::string job_name, std::stop_token shutdown)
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
    std::stop_source stop;
    std::stop_callback on_shutdown{shutdown, [&stop]() noexcept { stop.request_stop(); }};
    auto lock_error = [&](std::string reason) -> std::expected<job_run_outcome, std::string> {
        std::scoped_lock guard{mutex_};
        entry->last_attempt_at = attempt_time;
        ++entry->stats.failures;
        entry->stats.last_error = reason;
        return std::unexpected{std::move(reason)};
    };
    if (locks_ && !entry->def.local_only)
    try
    {
        auto acquired = co_await locks_->try_lock(
            std::format("job:{}", entry->def.name),
            {.ttl = entry->def.lock_ttl, .max_attempts = 1});
        if (!acquired)
            co_return lock_error(acquired.error());
        if (!acquired->has_value())
        {
            std::scoped_lock guard{mutex_};
            entry->last_attempt_at = attempt_time;
            ++entry->stats.skipped_locked;
            co_return job_run_outcome::skipped_locked;
        }
        lease = std::move(**acquired);
    }

    catch (const std::exception& ex) { co_return lock_error(ex.what()); }
    catch (...) { co_return lock_error("lock acquisition exception"); }

    bool lost = false;
    const auto started = std::chrono::steady_clock::now();
    auto work = [&]() -> cnetmod::task<std::expected<void, std::string>> {
        if (stop.stop_requested()) co_return std::unexpected{"job cancelled"};
        if (entry->def.guarded_handler)
            co_return co_await entry->def.guarded_handler(job_context{
                lease ? lease->token() : std::string_view{}, stop.get_token()});
        co_return co_await entry->def.handler();
    };
    std::expected<void, std::string> result;
    try
    {
        if (lease)
        {
            auto renew = [&]() -> cnetmod::task<bool> {
                auto extended = co_await lease->extend(entry->def.lock_ttl);
                co_return extended && *extended;
            };
            result = co_await concurrency::with_renewal(entry->def.lock_ttl,
                work, renew, lost, &stop);
            if (lost) result = std::unexpected{std::string{"job lease renewal failed"}};
        }
        else result = co_await work();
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
        try
        {
            auto released = co_await lease->release();
            if (!released || !*released) lost = true;
        }
        catch (...) { lost = true; }
        if (lost && result) result = std::unexpected{std::string{"job lease lost before release"}};
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();

    if (!result) logger::warn{"job {} failed: {}", job_name, result.error()};
    std::scoped_lock guard{mutex_};
    entry->last_attempt_at = attempt_time;
    ++entry->stats.runs;
    if (lost) ++entry->stats.lease_losses;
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
