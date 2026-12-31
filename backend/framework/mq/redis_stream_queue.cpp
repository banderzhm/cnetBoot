module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;
import cnetmod.io.io_context;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;

namespace cnetboot::framework::mq {
redis_stream_message_queue::redis_stream_message_queue(
    cnetmod::redis::redis_template& redis,
    cnetboot::framework::config::mq_options options) noexcept
    : redis_{&redis},
      options_{std::move(options)}
{}

auto redis_stream_message_queue::stream_key(std::string_view topic) const -> std::string
{
    return std::format("{}:mq:{}", options_.topic_prefix, topic);
}

auto redis_stream_message_queue::ensure_group(std::string_view stream)
    -> cnetmod::task<std::expected<void, std::string>>
{
    {
        co_await group_mutex_.lock();
        cnetmod::async_lock_guard access{group_mutex_, std::adopt_lock};
        if (ensured_streams_.contains(stream))
            co_return {};
    }

    const auto created = co_await redis_->xgroup_create(stream, options_.consumer_group);
    if (!created)
        co_return std::unexpected{created.error().message()};
    {
        co_await group_mutex_.lock();
        cnetmod::async_lock_guard access{group_mutex_, std::adopt_lock};
        ensured_streams_.insert(std::string{stream});
    }
    co_return {};
}

auto redis_stream_message_queue::publish(mq_message message)
    -> cnetmod::task<std::expected<std::string, std::string>>
{
    if (!redis_)
        co_return std::unexpected{"redis_stream_message_queue has no redis client"};
    if (message.topic.empty())
        co_return std::unexpected{"mq message topic must not be empty"};
    if (message.created_at_ms == 0)
        message.created_at_ms = cnetboot::framework::now_ms();

    const auto key = stream_key(message.topic);
    const auto envelope = detail::encode_envelope(message);

    co_return co_await detail::retry_on_jitter<std::string>(
        cnetmod::io_context::current(),
        3,
        std::chrono::milliseconds{150},
        [&]() -> cnetmod::task<std::expected<std::string, std::string>> {
            cnetmod::redis::stream_fields fields{{"envelope", envelope}};
            const cnetmod::redis::xadd_options trim{
                .maxlen = static_cast<std::size_t>(options_.stream_maxlen)
            };
            auto id = co_await redis_->xadd(key, std::move(fields), trim);
            if (!id)
                co_return std::unexpected{id.error().message()};
            co_return std::move(*id);
        },
        []() {});
}

auto redis_stream_message_queue::consume_batch(
    std::string_view topic,
    std::size_t max_count,
    mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    if (!redis_)
        co_return std::unexpected{"redis_stream_message_queue has no redis client"};
    if (!handler || max_count == 0)
        co_return std::size_t{0};

    const auto key = stream_key(topic);

    auto batch_res = co_await detail::retry_on_jitter<std::vector<mq_message>>(
        cnetmod::io_context::current(),
        3,
        std::chrono::milliseconds{150},
        [&]() -> cnetmod::task<std::expected<std::vector<mq_message>, std::string>> {
            if (const auto ok = co_await ensure_group(key); !ok)
                co_return std::unexpected{ok.error()};

            // Scan pending entries before reading new traffic. Keep the cursor even
            // when the scanned window contained no sufficiently idle messages.
            std::string cursor{"0-0"};
            {
                co_await group_mutex_.lock();
                cnetmod::async_lock_guard access{group_mutex_, std::adopt_lock};
                if (const auto it = claim_cursors_.find(key); it != claim_cursors_.end())
                    cursor = it->second;
            }
            std::vector<mq_message> batch;
            const auto append_entries = [&](const std::vector<cnetmod::redis::stream_entry>& entries) {
                for (const auto& entry : entries)
                {
                    for (const auto& [field, value] : entry.fields)
                    {
                        if (field != "envelope")
                            continue;
                        batch.push_back(detail::decode_envelope(entry.id, topic, value));
                        break;
                    }
                }
            };
            auto claimed = co_await redis_->xautoclaim(
                key,
                options_.consumer_group,
                options_.consumer_name,
                std::chrono::milliseconds{options_.claim_idle_ms},
                cursor,
                max_count);
            if (!claimed)
                co_return std::unexpected{"Redis XAUTOCLAIM: " + claimed.error().message()};
            {
                co_await group_mutex_.lock();
                cnetmod::async_lock_guard access{group_mutex_, std::adopt_lock};
                claim_cursors_[key] = std::move(claimed->next);
            }
            append_entries(claimed->entries);
            if (batch.size() >= max_count)
                co_return batch;

            const cnetmod::redis::xreadgroup_options read{
                .count = max_count - batch.size(),
                .block = std::chrono::milliseconds{batch.empty() ? options_.stream_block_ms : 0}
            };
            const auto fresh =
                co_await redis_->xreadgroup(key, options_.consumer_group, options_.consumer_name, read);
            if (!fresh)
                co_return std::unexpected{"Redis XREADGROUP: " + fresh.error().message()};
            append_entries(*fresh);
            co_return batch;
        },
        [this, &key]() -> cnetmod::task<void> {
            co_await group_mutex_.lock();
            cnetmod::async_lock_guard access{group_mutex_, std::adopt_lock};
            ensured_streams_.erase(key);
        });
    if (!batch_res)
        co_return std::unexpected{batch_res.error()};

    std::vector<std::string> ids;
    ids.reserve(batch_res->size());
    for (auto& msg : *batch_res)
    {
        if (co_await detail::dispatch(handler, msg) && !msg.id.empty())
            ids.push_back(std::move(msg.id));
    }
    if (ids.empty())
        co_return std::size_t{0};
    const auto handled = ids.size();
    auto ack = co_await redis_->xack(key, options_.consumer_group, std::move(ids));
    if (!ack)
        co_return std::unexpected{ack.error().message()};
    if (*ack != handled)
        co_return std::unexpected{std::format("Redis XACK confirmed {} of {} entries", *ack, handled)};
    co_return *ack;
}

} // namespace cnetboot::framework::mq
