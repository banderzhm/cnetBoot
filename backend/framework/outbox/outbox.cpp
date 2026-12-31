module cnetboot.framework.outbox;

import std;
import cnetmod.coro.mutex;
import cnetboot.framework.concurrency.lease_renewal;
import cnetmod.coro.task;

namespace cnetboot::framework::outbox {

auto in_memory_outbox_store::backlog(std::int64_t now_ms)
    -> cnetmod::task<std::expected<outbox_backlog, std::string>>
{
    outbox_backlog result;
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    for (const auto& [_, row] : events_)
    {
        if (row.status == outbox_status::pending)
            ++result.pending;
        if (row.status == outbox_status::processing)
            ++result.processing;
        if (row.status == outbox_status::dead_letter)
            ++result.dead_letters;
        if (row.status == outbox_status::pending || row.status == outbox_status::processing)
            result.overdue_ms = std::max(result.overdue_ms, now_ms - row.next_attempt_at_ms);
    }
    co_return result;
}

auto in_memory_outbox_store::append(outbox_event event)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    if (!event.event_key.empty())
        for (const auto& [id, row] : events_)
            if (row.tenant_id == event.tenant_id && row.event_key == event.event_key)
                co_return id;
    const auto id = next_id_++;
    event.id = id;
    event.status = outbox_status::pending;
    events_.emplace(id, std::move(event));
    co_return id;
}

auto in_memory_outbox_store::fetch_due(std::int64_t now_ms, std::size_t limit)
    -> cnetmod::task<std::expected<std::vector<outbox_event>, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    std::vector<outbox_event> due;
    for (const auto& [_, ev] : events_)
    {
        if ((ev.status == outbox_status::pending || ev.status == outbox_status::processing) &&
            ev.next_attempt_at_ms <= now_ms)
        {
            due.push_back(ev);
            if (due.size() >= limit)
                break;
        }
    }
    co_return due;
}

auto in_memory_outbox_store::claim(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    auto it = events_.find(event.id);
    if (it == events_.end() || it->second.lease_version != event.lease_version ||
        it->second.next_attempt_at_ms > now_ms ||
        (it->second.status != outbox_status::pending && it->second.status != outbox_status::processing))
        co_return false;
    it->second.status = outbox_status::processing;
    ++it->second.lease_version;
    it->second.next_attempt_at_ms = until_ms;
    co_return true;
}

auto in_memory_outbox_store::renew(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    auto it = events_.find(event.id);
    if (it == events_.end() || it->second.status != outbox_status::processing ||
        it->second.lease_version != event.lease_version || it->second.next_attempt_at_ms <= now_ms)
        co_return false;
    it->second.next_attempt_at_ms = until_ms;
    co_return true;
}

auto in_memory_outbox_store::mark_dispatched(const outbox_event& claim)
    -> cnetmod::task<std::expected<void, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = events_.find(claim.id);
    if (it == events_.end() || it->second.status != outbox_status::processing ||
        it->second.lease_version != claim.lease_version)
        co_return std::unexpected{"outbox claim lost"};
    it->second.status = outbox_status::dispatched;
    it->second.last_error.clear();
    co_return {};
}

auto in_memory_outbox_store::mark_retry(
    const outbox_event& claim,
    int retry_count,
    std::int64_t next_attempt_at_ms,
    std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = events_.find(claim.id);
    if (it == events_.end() || it->second.status != outbox_status::processing ||
        it->second.lease_version != claim.lease_version)
        co_return std::unexpected{"outbox claim lost"};
    it->second.status = outbox_status::pending;
    it->second.retry_count = retry_count;
    it->second.next_attempt_at_ms = next_attempt_at_ms;
    it->second.last_error = std::string{error_message};
    co_return {};
}

auto in_memory_outbox_store::mark_dead_letter(
    const outbox_event& claim,
    int retry_count,
    std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = events_.find(claim.id);
    if (it == events_.end() || it->second.status != outbox_status::processing ||
        it->second.lease_version != claim.lease_version)
        co_return std::unexpected{"outbox claim lost"};
    it->second.status = outbox_status::dead_letter;
    it->second.retry_count = retry_count;
    it->second.last_error = std::string{error_message};
    co_return {};
}

auto in_memory_outbox_store::replay_dead_letter(std::int64_t id, std::int64_t now_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = events_.find(id);
    if (it == events_.end() || it->second.status != outbox_status::dead_letter)
        co_return false;
    it->second.status = outbox_status::pending;
    it->second.retry_count = 0;
    it->second.next_attempt_at_ms = now_ms;
    it->second.last_error.clear();
    co_return true;
}

auto in_memory_outbox_store::count_by_status(outbox_status status)
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    std::size_t count{};
    for (const auto& [_, ev] : events_)
        if (ev.status == status)
            ++count;
    co_return count;
}

auto in_memory_outbox_store::find(std::int64_t id) -> cnetmod::task<std::optional<outbox_event>>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = events_.find(id);
    if (it == events_.end())
        co_return std::nullopt;
    co_return it->second;
}

outbox_relay::outbox_relay(std::shared_ptr<outbox_store> store, outbox_relay_options options) noexcept
    : store_{std::move(store)},
      options_{options}
{}

void outbox_relay::register_handler(std::string event_type, outbox_handler_fn handler)
{
    handlers_[std::move(event_type)] = std::move(handler);
}

auto outbox_relay::poll_once(std::int64_t now_ms, std::stop_token stop)
    -> cnetmod::task<std::expected<outbox_relay_report, std::string>>
{
    if (!store_)
        co_return std::unexpected{"outbox store is not configured"};

    auto fetched = co_await store_->fetch_due(now_ms, options_.batch_size);
    if (!fetched)
        co_return std::unexpected{fetched.error()};

    outbox_relay_report report{.fetched = fetched->size()};
    if (options_.lease_ttl.count() < 3)
        co_return std::unexpected{"outbox lease too short"};
    const auto started = std::chrono::steady_clock::now();
    auto clock_ms = [&] {
        return now_ms +
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started)
                .count();
    };
    for (auto& ev : *fetched)
    {
        if (stop.stop_requested())
            co_return std::unexpected{"relay cancelled"};
        const auto now = clock_ms();
        auto acquired = co_await store_->claim(ev, now, now + options_.lease_ttl.count());
        if (!acquired)
            co_return std::unexpected{acquired.error()};
        if (!*acquired)
            continue;
        if (stop.stop_requested())
            co_return std::unexpected{"relay cancelled"};
        ++ev.lease_version;
        ev.status = outbox_status::processing;
        ev.next_attempt_at_ms = now + options_.lease_ttl.count();
        auto handler_it = handlers_.find(ev.event_type);
        if (handler_it == handlers_.end())
            handler_it = handlers_.find("*");
        std::expected<void, std::string> delivered{
            std::unexpect,
            std::format("no handler registered for event_type '{}'", ev.event_type)
        };
        if (handler_it != handlers_.end())
        {
            try
            {
                bool lost = false;
                auto renew = [&]() -> cnetmod::task<bool> {
                    const auto tick = clock_ms();
                    auto ok = co_await store_->renew(ev, tick, tick + options_.lease_ttl.count());
                    co_return ok && *ok;
                };
                auto work = [&] {
                    return handler_it->second(ev);
                };
                delivered = co_await concurrency::with_renewal(options_.lease_ttl, work, renew, lost);
                if (lost)
                    co_return std::unexpected{"outbox lease renewal failed"};
            }
            catch (const std::exception& ex)
            {
                delivered = std::unexpected{std::string{ex.what()}};
            }
            catch (...)
            {
                delivered = std::unexpected{std::string{"unknown outbox handler exception"}};
            }
        }

        if (delivered)
        {
            auto saved = co_await store_->mark_dispatched(ev);
            if (!saved)
                co_return std::unexpected{saved.error()};
            ++report.dispatched;
            continue;
        }

        const int next_retry = ev.retry_count + 1;
        if (next_retry >= ev.max_retries)
        {
            auto saved = co_await store_->mark_dead_letter(ev, next_retry, delivered.error());
            if (!saved)
                co_return std::unexpected{saved.error()};
            ++report.dead_lettered;
        }
        else
        {
            const auto shift = static_cast<unsigned>(std::min(next_retry - 1, 10));
            const auto backoff = std::min(
                options_.max_backoff_ms,
                options_.base_backoff_ms * (std::int64_t{1} << shift));
            auto saved =
                co_await store_->mark_retry(ev, next_retry, clock_ms() + backoff, delivered.error());
            if (!saved)
                co_return std::unexpected{saved.error()};
            ++report.retried;
        }
    }

    co_return report;
}

} // namespace cnetboot::framework::outbox
