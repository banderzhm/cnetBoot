module cnetboot.framework.mq.message_queue;

import std;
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
{
}

auto redis_stream_message_queue::stream_key(std::string_view topic) const -> std::string
{
    return std::format("{}:mq:{}", options_.topic_prefix, topic);
}

auto redis_stream_message_queue::ensure_group(std::string_view stream)
    -> cnetmod::task<std::expected<void, std::string>>
{
    {
        std::lock_guard lock{group_mutex_};
        if (ensured_streams_.contains(stream))
            co_return {};
    }

    auto pipe = redis_->pipeline();
    const std::vector<std::string> cmd{
        "XGROUP", "CREATE", std::string{stream}, options_.consumer_group, "0", "MKSTREAM",
    };
    pipe.raw_command(cmd);
    const auto res = co_await redis_->execute(pipe);
    if (!res)
        co_return std::unexpected{res.error().message()};
    // BUSYGROUP error means the consumer group already exists, which is healthy.
    {
        std::lock_guard lock{group_mutex_};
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
        cnetmod::io_context::current(), 3, std::chrono::milliseconds{150},
        [&]() -> cnetmod::task<std::expected<std::string, std::string>>
        {
            auto pipe = redis_->pipeline();
            const std::vector<std::string> cmd{
                "XADD", key, "MAXLEN", "~", std::to_string(options_.stream_maxlen),
                "*", "envelope", envelope,
            };
            pipe.raw_command(cmd);
            const auto res = co_await redis_->execute(pipe);
            if (!res)
                co_return std::unexpected{res.error().message()};
            if (res->empty() || !(*res)[0])
                co_return std::unexpected{"redis XADD returned empty or error reply"};

            const auto& nodes = (*res)[0].value();
            if (!nodes.empty() && !nodes[0].value.empty())
                co_return nodes[0].value;
            co_return std::format("{}-0", message.created_at_ms);
        },
        []() {});
}

auto redis_stream_message_queue::consume_batch(std::string_view topic,
    std::size_t max_count, mq_consumer_handler handler)
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    if (!redis_)
        co_return std::unexpected{"redis_stream_message_queue has no redis client"};
    if (!handler || max_count == 0)
        co_return std::size_t{0};

    const auto key = stream_key(topic);

    auto batch_res = co_await detail::retry_on_jitter<std::vector<mq_message>>(
        cnetmod::io_context::current(), 3, std::chrono::milliseconds{150},
        [&]() -> cnetmod::task<std::expected<std::vector<mq_message>, std::string>>
        {
            if (const auto ok = co_await ensure_group(key); !ok)
                co_return std::unexpected{ok.error()};

            // Scan pending entries before reading new traffic. Keep the cursor even
            // when the scanned window contained no sufficiently idle messages.
            std::string cursor{"0-0"};
            {
                std::lock_guard lock{group_mutex_};
                if (const auto it = claim_cursors_.find(key); it != claim_cursors_.end())
                    cursor = it->second;
            }
            std::vector<mq_message> batch;
            const auto append_entries = [&](const auto& nodes)
            {
                // Both commands return [id, [field, value, ...]] entries. Do not
                // mistake the claim cursor or deleted IDs for message IDs.
                for (std::size_t i = 2; i + 1 < nodes.size(); ++i)
                {
                    if (nodes[i].value == "envelope" && nodes[i - 1].is_aggregate() &&
                        !nodes[i - 2].value.empty())
                    {
                        batch.push_back(detail::decode_envelope(nodes[i - 2].value, topic, nodes[i + 1].value));
                        ++i;
                    }
                }
            };
            auto claim = redis_->pipeline();
            const std::vector<std::string> pending{
                "XAUTOCLAIM", key, options_.consumer_group, options_.consumer_name,
                std::to_string(options_.claim_idle_ms), cursor, "COUNT", std::to_string(max_count),
            };
            claim.raw_command(pending);
            const auto claimed = co_await redis_->execute(claim);
            if (!claimed)
                co_return std::unexpected{claimed.error().message()};
            if (claimed->empty() || !claimed->front() || claimed->front()->size() < 3 ||
                !claimed->front()->front().is_aggregate())
                co_return std::unexpected{"Redis XAUTOCLAIM failed (requires Redis 6.2+)"};
            const auto& reply = *claimed->front();
            {
                std::lock_guard lock{group_mutex_};
                claim_cursors_[key] = reply[1].value;
            }
            append_entries(reply);
            if (batch.size() >= max_count)
                co_return batch;

            auto pipe = redis_->pipeline();
            const std::vector<std::string> cmd{
                "XREADGROUP", "GROUP", options_.consumer_group, options_.consumer_name,
                "COUNT", std::to_string(max_count - batch.size()), "STREAMS", key, ">",
            };
            pipe.raw_command(cmd);
            const auto res = co_await redis_->execute(pipe);
            if (!res)
                co_return std::unexpected{res.error().message()};
            if (res->empty() || !res->front() ||
                (!res->front()->empty() && res->front()->front().is_error()))
                co_return std::unexpected{"Redis XREADGROUP failed"};
            append_entries(*res->front());
            co_return batch;
        },
        [this, &key]() {
            std::lock_guard lock{group_mutex_};
            ensured_streams_.erase(key);
        });
    if (!batch_res)
        co_return std::unexpected{batch_res.error()};

    std::size_t acked = 0;
    for (const auto& msg : *batch_res)
    {
        const auto handled = co_await detail::dispatch(handler, msg);
        if (handled && !msg.id.empty())
        {
            auto ack_pipe = redis_->pipeline();
            const std::vector<std::string> ack_cmd{
                "XACK", key, options_.consumer_group, msg.id,
            };
            ack_pipe.raw_command(ack_cmd);
            const auto ack = co_await redis_->execute(ack_pipe);
            if (!ack)
                co_return std::unexpected{ack.error().message()};
            if (ack->empty() || !ack->front() || ack->front()->size() != 1 ||
                ack->front()->front().data_type != cnetmod::redis::resp3_type::number ||
                ack->front()->front().value != "1")
                co_return std::unexpected{"Redis XACK did not confirm the pending entry"};
            ++acked;
        }
    }
    co_return acked;
}


} // namespace cnetboot::framework::mq
