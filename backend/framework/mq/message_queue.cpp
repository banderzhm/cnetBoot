module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;

namespace cnetboot::framework::mq {
namespace {

[[nodiscard]] auto encode_envelope(const mq_message& msg) -> std::string
{
    cnetmod::json::document doc = cnetmod::json::object({
        {"tenant_id", msg.tenant_id},
        {"event_type", msg.event_type},
        {"payload_json", msg.payload_json},
        {"created_at_ms", msg.created_at_ms},
    });
    return cnetmod::json::write_document(doc).value_or("{}");
}

[[nodiscard]] auto decode_envelope(std::string_view id, std::string_view topic,
    std::string_view raw) -> mq_message
{
    mq_message out{
        .id = std::string{id},
        .topic = std::string{topic},
    };
    if (const auto doc = cnetmod::json::parse_document(raw); doc && doc->is_object())
    {
        out.tenant_id = cnetmod::json::value_or(*doc, "tenant_id", std::string{});
        out.event_type = cnetmod::json::value_or(*doc, "event_type", std::string{});
        out.payload_json = cnetmod::json::value_or(*doc, "payload_json", std::string{});
        out.created_at_ms = cnetmod::json::value_or(*doc, "created_at_ms", std::int64_t{0});
    }
    return out;
}

} // namespace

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
        std::lock_guard lock{mutex_};
        topics_[message.topic].push_back(std::move(message));
    }
    co_return id;
}

auto in_memory_message_queue::consume_batch(std::string_view topic,
    std::size_t max_count, mq_consumer_handler handler)
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    if (!handler || max_count == 0)
        co_return std::size_t{0};

    std::vector<mq_message> batch;
    {
        std::lock_guard lock{mutex_};
        const auto it = topics_.find(topic);
        if (it == topics_.end())
            co_return std::size_t{0};
        while (!it->second.empty() && batch.size() < max_count)
        {
            batch.push_back(std::move(it->second.front()));
            it->second.pop_front();
        }
    }

    std::size_t acked = 0;
    std::vector<mq_message> failed;
    for (auto& msg : batch)
    {
        const auto res = co_await handler(msg);
        if (res)
            ++acked;
        else
            failed.push_back(std::move(msg));
    }

    if (!failed.empty())
    {
        std::lock_guard lock{mutex_};
        auto& q = topics_[std::string{topic}];
        for (auto it = failed.rbegin(); it != failed.rend(); ++it)
            q.push_front(std::move(*it));
    }
    co_return acked;
}

auto in_memory_message_queue::pending_count(std::string_view topic) const -> std::size_t
{
    std::lock_guard lock{mutex_};
    const auto it = topics_.find(topic);
    return it == topics_.end() ? 0 : it->second.size();
}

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
    const auto envelope = encode_envelope(message);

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
    if (const auto ok = co_await ensure_group(key); !ok)
        co_return std::unexpected{ok.error()};

    auto pipe = redis_->pipeline();
    const std::vector<std::string> cmd{
        "XREADGROUP", "GROUP", options_.consumer_group, options_.consumer_name,
        "COUNT", std::to_string(max_count), "STREAMS", key, ">",
    };
    pipe.raw_command(cmd);
    const auto res = co_await redis_->execute(pipe);
    if (!res)
        co_return std::unexpected{res.error().message()};
    if (res->empty() || !(*res)[0])
        co_return std::size_t{0};

    // Flat RESP3 node scan: pairs of (entry_id, ..., "envelope", json_payload).
    const auto& nodes = (*res)[0].value();
    std::vector<mq_message> batch;
    std::string last_id;
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        const auto& val = nodes[i].value;
        if (val == "envelope" && i + 1 < nodes.size())
        {
            batch.push_back(decode_envelope(last_id, topic, nodes[i + 1].value));
            ++i;
        }
        else if (val.find('-') != std::string::npos && val.size() >= 10)
        {
            last_id = val;
        }
    }

    std::size_t acked = 0;
    for (const auto& msg : batch)
    {
        const auto handled = co_await handler(msg);
        if (handled && !msg.id.empty())
        {
            auto ack_pipe = redis_->pipeline();
            const std::vector<std::string> ack_cmd{
                "XACK", key, options_.consumer_group, msg.id,
            };
            ack_pipe.raw_command(ack_cmd);
            (void)co_await redis_->execute(ack_pipe);
            ++acked;
        }
    }
    co_return acked;
}

auto make_message_queue(const cnetboot::framework::config::mq_options& options,
    cnetmod::redis::redis_template* redis)
    -> std::expected<std::shared_ptr<message_queue>, std::string>
{
    if (const auto valid = cnetboot::framework::config::validate_mq_options(options); !valid)
        return std::unexpected{valid.error()};

    if (options.backend == "outbox")
        return std::make_shared<in_memory_message_queue>();

    if (options.backend == "redis_stream")
    {
        if (!redis)
            return std::unexpected{"mq.backend=redis_stream requires an active Redis client"};
        return std::make_shared<redis_stream_message_queue>(*redis, options);
    }

    if (options.backend == "amqp")
    {
#ifdef CNETMOD_HAS_PROTOCOL_AMQP091
        return std::unexpected{"amqp adapter requires amqp091_service wiring"};
#else
        return std::unexpected{
            "mq.backend=amqp requires cnetmod built with -DCNETMOD_ENABLE_AMQP091=ON"};
#endif
    }
    if (options.backend == "kafka")
    {
#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
        return std::unexpected{"kafka adapter requires kafka_service wiring"};
#else
        return std::unexpected{
            "mq.backend=kafka requires cnetmod built with -DCNETMOD_ENABLE_KAFKA=ON"};
#endif
    }
    if (options.backend == "mqtt")
    {
#ifdef CNETMOD_HAS_PROTOCOL_MQTT
        return std::unexpected{"mqtt adapter requires mqtt_service wiring"};
#else
        return std::unexpected{
            "mq.backend=mqtt requires cnetmod built with -DCNETMOD_ENABLE_MQTT=ON"};
#endif
    }
    return std::unexpected{std::format("unsupported mq.backend '{}'", options.backend)};
}

} // namespace cnetboot::framework::mq
