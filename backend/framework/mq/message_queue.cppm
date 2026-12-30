export module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.task;
import cnetmod.io.io_context;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;

export namespace cnetboot::framework::mq {

struct mq_message
{
    std::string id;
    std::string topic;
    std::string tenant_id;
    std::string event_type;
    std::string payload_json;
    std::int64_t created_at_ms{0};
    std::int64_t outbox_id{0}; // Separate from broker acknowledgment IDs.
};

using mq_consumer_handler = std::function<
    cnetmod::task<std::expected<void, std::string>>(const mq_message&)>;

/// Unified asynchronous message queue abstraction for outbox fan-out,
/// scheduled task triggers, and multi-node consumer-group load balancing.
class message_queue
{
public:
    virtual ~message_queue() = default;

    [[nodiscard]] virtual auto backend_name() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> = 0;

    [[nodiscard]] virtual auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> = 0;
};

/// In-memory FIFO queue for dev_memory and deterministic tests.
class in_memory_message_queue final : public message_queue
{
public:
    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "memory";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override;

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override;

    [[nodiscard]] auto pending_count(std::string_view topic) const -> std::size_t;

private:
    mutable std::mutex mutex_;
    std::map<std::string, std::deque<mq_message>, std::less<>> topics_;
    std::atomic<std::uint64_t> sequence_{0};
};

/// Production Redis Streams queue powered by cnetmod::redis::redis_template
/// (XADD MAXLEN ~ / XGROUP CREATE MKSTREAM / XREADGROUP / XACK).
class redis_stream_message_queue final : public message_queue
{
public:
    redis_stream_message_queue(cnetmod::redis::redis_template& redis,
        cnetboot::framework::config::mq_options options) noexcept;

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "redis_stream";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override;

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override;

private:
    [[nodiscard]] auto stream_key(std::string_view topic) const -> std::string;
    [[nodiscard]] auto ensure_group(std::string_view stream)
        -> cnetmod::task<std::expected<void, std::string>>;

    cnetmod::redis::redis_template* redis_{nullptr};
    cnetboot::framework::config::mq_options options_;
    mutable std::mutex group_mutex_;
    std::set<std::string, std::less<>> ensured_streams_;
    std::map<std::string, std::string, std::less<>> claim_cursors_;
};

/// Constructs the configured message_queue backend (fail-closed if an optional
/// cnetmod protocol such as AMQP091/Kafka/MQTT is requested without being enabled
/// at SDK build time).
[[nodiscard]] auto make_message_queue(
    const cnetboot::framework::config::mq_options& options,
    cnetmod::redis::redis_template* redis = nullptr,
    cnetmod::io_context* io = nullptr)
    -> std::expected<std::shared_ptr<message_queue>, std::string>;

} // namespace cnetboot::framework::mq
