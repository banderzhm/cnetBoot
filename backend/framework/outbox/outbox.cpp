module cnetboot.framework.outbox;

import std;
import cnetmod.coro.task;

namespace cnetboot::framework::outbox {

auto in_memory_outbox_store::append(outbox_event event)
    -> cnetmod::task<std::expected<std::int64_t, std::string>>
{
    std::scoped_lock guard{mutex_};
    const auto id = next_id_++;
    event.id = id;
    event.status = outbox_status::pending;
    events_.emplace(id, std::move(event));
    co_return id;
}

auto in_memory_outbox_store::fetch_due(std::int64_t now_ms, std::size_t limit)
    -> cnetmod::task<std::expected<std::vector<outbox_event>, std::string>>
{
    std::scoped_lock guard{mutex_};
    std::vector<outbox_event> due;
    for (const auto& [_, ev] : events_)
    {
        if (ev.status == outbox_status::pending && ev.next_attempt_at_ms <= now_ms)
        {
            due.push_back(ev);
            if (due.size() >= limit)
                break;
        }
    }
    co_return due;
}

auto in_memory_outbox_store::mark_dispatched(std::int64_t id)
    -> cnetmod::task<std::expected<void, std::string>>
{
    std::scoped_lock guard{mutex_};
    const auto it = events_.find(id);
    if (it == events_.end())
        co_return std::unexpected{"outbox event not found"};
    it->second.status = outbox_status::dispatched;
    it->second.last_error.clear();
    co_return {};
}

auto in_memory_outbox_store::mark_retry(
    std::int64_t id, int retry_count, std::int64_t next_attempt_at_ms,
    std::string_view error_message)
    -> cnetmod::task<std::expected<void, std::string>>
{
    std::scoped_lock guard{mutex_};
    const auto it = events_.find(id);
    if (it == events_.end())
        co_return std::unexpected{"outbox event not found"};
    it->second.status = outbox_status::pending;
    it->second.retry_count = retry_count;
    it->second.next_attempt_at_ms = next_attempt_at_ms;
    it->second.last_error = std::string{error_message};
    co_return {};
}

auto in_memory_outbox_store::mark_dead_letter(
    std::int64_t id, int retry_count, std::string_view error_message)
    -> cnetmod::task<std::expected<void, std::string>>
{
    std::scoped_lock guard{mutex_};
    const auto it = events_.find(id);
    if (it == events_.end())
        co_return std::unexpected{"outbox event not found"};
    it->second.status = outbox_status::dead_letter;
    it->second.retry_count = retry_count;
    it->second.last_error = std::string{error_message};
    co_return {};
}

auto in_memory_outbox_store::replay_dead_letter(std::int64_t id, std::int64_t now_ms)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    std::scoped_lock guard{mutex_};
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
    std::scoped_lock guard{mutex_};
    std::size_t count{};
    for (const auto& [_, ev] : events_)
        if (ev.status == status)
            ++count;
    co_return count;
}

auto in_memory_outbox_store::find(std::int64_t id) -> std::optional<outbox_event>
{
    std::scoped_lock guard{mutex_};
    const auto it = events_.find(id);
    if (it == events_.end())
        return std::nullopt;
    return it->second;
}

outbox_relay::outbox_relay(
    std::shared_ptr<outbox_store> store, outbox_relay_options options) noexcept
    : store_{std::move(store)}, options_{options}
{
}

void outbox_relay::register_handler(std::string event_type, outbox_handler_fn handler)
{
    handlers_[std::move(event_type)] = std::move(handler);
}

auto outbox_relay::poll_once(std::int64_t now_ms)
    -> cnetmod::task<std::expected<outbox_relay_report, std::string>>
{
    if (!store_)
        co_return std::unexpected{"outbox store is not configured"};

    const auto fetched = co_await store_->fetch_due(now_ms, options_.batch_size);
    if (!fetched)
        co_return std::unexpected{fetched.error()};

    outbox_relay_report report{.fetched = fetched->size()};
    for (const auto& ev : *fetched)
    {
        auto handler_it = handlers_.find(ev.event_type);
        if (handler_it == handlers_.end())
            handler_it = handlers_.find("*");
        std::expected<void, std::string> delivered{
            std::unexpect, std::format("no handler registered for event_type '{}'", ev.event_type)};
        if (handler_it != handlers_.end())
        {
            try
            {
                delivered = co_await handler_it->second(ev);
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
            (void)co_await store_->mark_dispatched(ev.id);
            ++report.dispatched;
            continue;
        }

        const int next_retry = ev.retry_count + 1;
        if (next_retry >= ev.max_retries)
        {
            (void)co_await store_->mark_dead_letter(ev.id, next_retry, delivered.error());
            ++report.dead_lettered;
        }
        else
        {
            const auto shift = static_cast<unsigned>(std::min(next_retry - 1, 10));
            const auto backoff = std::min(
                options_.max_backoff_ms,
                options_.base_backoff_ms * (std::int64_t{1} << shift));
            (void)co_await store_->mark_retry(
                ev.id, next_retry, now_ms + backoff, delivered.error());
            ++report.retried;
        }
    }

    co_return report;
}

} // namespace cnetboot::framework::outbox
