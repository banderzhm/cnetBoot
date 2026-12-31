module cnetboot.framework.scheduler.job_scheduler;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.core.log;
import cnetboot.framework.concurrency.lease_renewal;
import cnetmod.coro.task;
import cnetmod.coro.cancel;
import cnetboot.framework.concurrency.distributed_lock;

namespace cnetboot::framework::scheduler {

distributed_job_scheduler::distributed_job_scheduler(
    std::shared_ptr<cnetboot::framework::concurrency::distributed_lock_manager> locks) noexcept
    : locks_{std::move(locks)}
{}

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

    auto entry = std::make_shared<job_entry>();
    entry->def = std::move(job);
    const auto& name = entry->def.name;
    std::shared_ptr<const host> runtime;
    if (!registry_.update([&](registry& next) {
            runtime = next.starting ? nullptr : next.runtime;
            return next.jobs.emplace(name, entry).second;
        }))
        return std::unexpected{std::format("duplicate job name '{}'", name)};

    // The startup loop picks up any registrations made from its spawn callbacks.
    if (!runtime)
        return {};
    const auto spawned = spawn_job_loop(*runtime, entry->def);
    const auto published = registry_.update([&](registry& next) {
        if (next.runtime != runtime)
            return false;
        if (spawned)
            next.scheduled.emplace(name, clock::now());
        else
            next.jobs.erase(name);
        return true;
    });
    // Registration survived a concurrent stop. Its next generation owns scheduling.
    if (!published)
        return {};
    if (!spawned)
        return std::unexpected{
            std::format("failed to start job '{}': {}", name, spawned.error().message())
        };
    return {};
}

auto distributed_job_scheduler::spawn_job_loop(const host& runtime, const scheduled_job_definition& job)
    -> std::expected<void, std::error_code>
{
    auto weak_self = weak_from_this();
    auto job_name = job.name;
    const auto interval = job.interval;
    const bool run_immediately = job.run_immediately;
    auto sleeper = runtime.sleep;
    const auto task_name = std::format("cnetboot-job-{}", job_name);
    auto loop = [weak_self = std::move(weak_self),
                    job_name = std::move(job_name),
                    interval,
                    run_immediately,
                    sleeper = std::move(sleeper),
                    generation = runtime.live](
                    cnetmod::cancel_token& token) -> cnetmod::task<std::expected<void, std::error_code>> {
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
    // No registry mutation or lock spans a host callback.
    try
    {
        return runtime.spawn(task_name, std::move(loop));
    }
    catch (...)
    {
        return std::unexpected{std::make_error_code(std::errc::io_error)};
    }
}

auto distributed_job_scheduler::start_all(job_spawn_fn spawner, job_sleep_fn sleeper)
    -> std::expected<std::size_t, std::error_code>
{
    if (!spawner || !sleeper || weak_from_this().expired())
        return std::unexpected{std::make_error_code(std::errc::invalid_argument)};

    auto runtime = std::make_shared<host>(host{std::move(spawner), std::move(sleeper)});
    bool busy = false;
    if (!registry_.update([&](registry& next) {
            busy = next.starting;
            if (next.runtime)
                return false;
            next.runtime = runtime;
            next.starting = true;
            return true;
        }))
    {
        if (busy)
            return std::unexpected{std::make_error_code(std::errc::operation_in_progress)};
        return 0U;
    }

    std::unordered_map<std::string, clock::time_point> launched;
    for (;;)
    {
        auto current = registry_.read();
        if (current->runtime != runtime)
            return std::unexpected{std::make_error_code(std::errc::operation_canceled)};
        for (const auto& [name, entry] : current->jobs)
        {
            if (launched.contains(name))
                continue;
            if (!runtime->live->load())
                return std::unexpected{std::make_error_code(std::errc::operation_canceled)};
            if (auto result = spawn_job_loop(*runtime, entry->def); !result)
            {
                detach(runtime);
                return std::unexpected{result.error()};
            }
            launched.emplace(name, clock::now());
        }
        if (registry_.update([&](registry& next) {
                if (next.runtime != runtime || next.jobs.size() != launched.size())
                    return false;
                next.scheduled = launched;
                next.starting = false;
                return true;
            }))
            return launched.size();
    }
}

void distributed_job_scheduler::detach(const std::shared_ptr<const host>& runtime)
{
    if (!runtime)
        return;
    runtime->live->store(false);
    registry_.update([&](registry& next) {
        if (next.runtime != runtime)
            return false;
        next.runtime.reset();
        next.scheduled.clear();
        next.starting = false;
        return true;
    });
}

void distributed_job_scheduler::stop() noexcept
{
    detach(registry_.read()->runtime);
}

auto distributed_job_scheduler::is_started() const noexcept -> bool
{
    const auto state = registry_.read();
    return state->runtime && !state->starting;
}

auto distributed_job_scheduler::is_entry_stalled(
    const registry& state,
    const scheduled_job_definition& job,
    const execution& progress,
    clock::time_point now) noexcept -> bool
{
    if (!state.runtime || state.starting)
        return false;
    const auto start = state.scheduled.find(job.name);
    if (start == state.scheduled.end())
        return true;
    const auto threshold = std::max(job.interval * 2, job.interval + job.lock_ttl);
    return now - std::max(start->second, progress.last_attempt) > threshold;
}

auto distributed_job_scheduler::has_stalled_jobs() const -> bool
{
    const auto state = registry_.read();
    if (!state->runtime || state->starting)
        return false;
    const auto now = clock::now();
    for (const auto& [_, entry] : state->jobs)
        if (is_entry_stalled(*state, entry->def, *entry->progress.read(), now))
            return true;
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
        const auto state = registry_.read();
        const auto it = state->jobs.find(job_name);
        if (it == state->jobs.end())
            co_return std::unexpected{std::format("unknown job '{}'", job_name)};
        entry = it->second;
    }

    const auto attempt_time = std::chrono::steady_clock::now();
    std::optional<cnetboot::framework::concurrency::lock_lease> lease;
    std::stop_source stop;
    std::stop_callback on_shutdown{shutdown, [&stop]() noexcept { stop.request_stop(); }};
    auto lock_error = [&](std::string reason) -> std::expected<job_run_outcome, std::string> {
        entry->progress.update([&](execution& next) {
            next.last_attempt = std::max(next.last_attempt, attempt_time);
            ++next.stats.failures;
            next.stats.last_error = reason;
        });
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
                entry->progress.update([&](execution& next) {
                    next.last_attempt = std::max(next.last_attempt, attempt_time);
                    ++next.stats.skipped_locked;
                });
                co_return job_run_outcome::skipped_locked;
            }
            lease = std::move(**acquired);
        }

        catch (const std::exception& ex)
        {
            co_return lock_error(ex.what());
        }
        catch (...)
        {
            co_return lock_error("lock acquisition exception");
        }

    bool lost = false;
    const auto started = std::chrono::steady_clock::now();
    auto work = [&]() -> cnetmod::task<std::expected<void, std::string>> {
        if (stop.stop_requested())
            co_return std::unexpected{"job cancelled"};
        if (entry->def.guarded_handler)
            co_return co_await entry->def.guarded_handler(
                job_context{lease ? lease->token() : std::string_view{}, stop.get_token()});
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
            result = co_await concurrency::with_renewal(entry->def.lock_ttl, work, renew, lost, &stop);
            if (lost)
                result = std::unexpected{std::string{"job lease renewal failed"}};
        }
        else
            result = co_await work();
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
            if (!released || !*released)
                lost = true;
        }
        catch (...)
        {
            lost = true;
        }
        if (lost && result)
            result = std::unexpected{std::string{"job lease lost before release"}};
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started)
                                .count();

    if (!result)
        logger::warn{"job {} failed: {}", job_name, result.error()};
    entry->progress.update([&](execution& next) {
        next.last_attempt = std::max(next.last_attempt, attempt_time);
        ++next.stats.runs;
        if (lost)
            ++next.stats.lease_losses;
        next.stats.last_duration_ms = elapsed_ms;
        if (result)
            next.stats.last_error.clear();
        else
        {
            ++next.stats.failures;
            next.stats.last_error = result.error();
        }
    });
    co_return result ? job_run_outcome::executed : job_run_outcome::failed;
}

auto distributed_job_scheduler::stats() const -> std::vector<job_execution_stats>
{
    const auto now = clock::now();
    const auto state = registry_.read();
    std::vector<job_execution_stats> out;
    out.reserve(state->jobs.size());
    for (const auto& [name, entry] : state->jobs)
    {
        auto progress = entry->progress.read();
        auto copy = progress->stats;
        copy.name = name;
        copy.interval = entry->def.interval;
        copy.scheduled = state->scheduled.contains(name);
        copy.stalled = is_entry_stalled(*state, entry->def, *progress, now);
        out.push_back(std::move(copy));
    }
    std::ranges::sort(out, {}, &job_execution_stats::name);
    return out;
}

} // namespace cnetboot::framework::scheduler
