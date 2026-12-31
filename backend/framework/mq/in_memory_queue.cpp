module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;
import cnetboot.framework.time;

namespace cnetboot::framework::mq {
auto in_memory_message_queue::publish(mq_message message)
    -> cnetmod::task<std::expected<std::string, std::string>>
{
    if (message.topic.empty())
        co_return std::unexpected{"mq message topic must not be empty"};
    if (message.created_at_ms == 0)
        message.created_at_ms = cnetboot::framework::now_ms();
    if (message.id.empty())
    {
        const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
        message.id = std::format("{}-{}", message.created_at_ms, seq);
    }
    const auto id = message.id;
    {
        co_await mutex_.lock();
        cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
        topics_[message.topic].push_back(std::move(message));
    }
    co_return id;
}

auto in_memory_message_queue::consume_batch(
    std::string_view topic,
    std::size_t max_count,
    mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    if (!handler || max_count == 0)
        co_return std::size_t{0};

    std::deque<mq_message>* queue;
    {
        co_await mutex_.lock();
        cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
        const auto it = topics_.find(topic);
        if (it == topics_.end())
            co_return std::size_t{0};
        queue = &it->second;
    }
    co_return co_await detail::consume_buffer(*queue, mutex_, max_count, std::move(handler));
}

auto in_memory_message_queue::pending_count(std::string_view topic) const -> cnetmod::task<std::size_t>
{
    co_await mutex_.lock();
    cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
    const auto it = topics_.find(topic);
    co_return it == topics_.end() ? 0 : it->second.size();
}

} // namespace cnetboot::framework::mq
