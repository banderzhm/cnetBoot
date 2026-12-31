export module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;
import cnetmod.coro.timer;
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

using mq_consumer_handler =
    std::function<cnetmod::task<std::expected<void, std::string>>(const mq_message&)>;

/// Unified asynchronous message queue abstraction for outbox fan-out,
/// scheduled task triggers, and multi-node consumer-group load balancing.
class message_queue
{
public:
    virtual ~message_queue() = default;

    [[nodiscard]] virtual auto backend_name() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> = 0;

    [[nodiscard]] virtual auto consume_batch(
        std::string_view topic,
        std::size_t max_count,
        mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>> = 0;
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

    [[nodiscard]] auto consume_batch(
        std::string_view topic,
        std::size_t max_count,
        mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>> override;

    [[nodiscard]] auto pending_count(std::string_view topic) const -> cnetmod::task<std::size_t>;

private:
    mutable cnetmod::async_mutex mutex_;
    std::map<std::string, std::deque<mq_message>, std::less<>> topics_;
    std::atomic<std::uint64_t> sequence_{0};
};

/// Production Redis Streams queue powered by cnetmod::redis::redis_template
/// (XADD MAXLEN ~ / XGROUP CREATE MKSTREAM / XREADGROUP / XACK).
class redis_stream_message_queue final : public message_queue
{
public:
    redis_stream_message_queue(
        cnetmod::redis::redis_template& redis,
        cnetboot::framework::config::mq_options options) noexcept;

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "redis_stream";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override;

    [[nodiscard]] auto consume_batch(
        std::string_view topic,
        std::size_t max_count,
        mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>> override;

private:
    [[nodiscard]] auto stream_key(std::string_view topic) const -> std::string;
    [[nodiscard]] auto ensure_group(std::string_view stream)
        -> cnetmod::task<std::expected<void, std::string>>;

    cnetmod::redis::redis_template* redis_{nullptr};
    cnetboot::framework::config::mq_options options_;
    mutable cnetmod::async_mutex group_mutex_;
    std::set<std::string, std::less<>> ensured_streams_;
    std::map<std::string, std::string, std::less<>> claim_cursors_;
};

/// Constructs the configured message_queue backend (fail-closed if an optional
/// cnetmod protocol such as AMQP091/Kafka/MQTT is requested without being enabled
/// at SDK build time).
[[nodiscard]] auto make_message_queue(
    const cnetboot::framework::config::mq_options& options,
    cnetmod::redis::redis_template* redis = nullptr,
    cnetmod::io_context* io = nullptr) -> std::expected<std::shared_ptr<message_queue>, std::string>;

} // namespace cnetboot::framework::mq

namespace cnetboot::framework::mq::detail {

template <class T>
struct broker_inbox
{
    cnetmod::async_mutex gate;
    std::map<std::string, std::deque<T>, std::less<>> queues;

    // Broker callbacks cannot suspend. Publish each delivery once, without posting
    // a deferred task that could be overtaken by the next callback.
    void deliver(std::string topic, T item)
    {
        auto* node = new delivery{std::move(topic), std::move(item), pending.load()};
        while (!pending.compare_exchange_weak(node->next, node))
        {}
    }

    // Consumers hold gate. Detach one batch and restore publication order.
    void drain()
    {
        delivery* fifo = nullptr;
        for (auto* node = pending.exchange(nullptr); node;)
        {
            auto* next = node->next;
            node->next = fifo;
            fifo = node;
            node = next;
        }
        batch items{fifo};
        while (items)
        {
            queues[items->topic].push_back(std::move(items->item));
            auto* head = items.release();
            items.reset(head->next);
            delete head;
        }
    }

    ~broker_inbox()
    {
        batch remaining{pending.exchange(nullptr)};
    }

private:
    struct delivery
    {
        std::string topic;
        T item;
        delivery* next;
    };
    struct destroy_batch
    {
        void operator()(delivery* head) const noexcept
        {
            while (head)
            {
                auto* next = head->next;
                delete head;
                head = next;
            }
        }
    };
    using batch = std::unique_ptr<delivery, destroy_batch>;
    std::atomic<delivery*> pending{};
};

struct parsed_broker
{
    std::string host{"127.0.0.1"};
    std::uint16_t port{0};
    bool tls{false};
};
auto parse_broker_url(std::string_view, std::uint16_t) -> parsed_broker;
auto encode_envelope(const mq_message&) -> std::string;
auto decode_envelope(std::string_view, std::string_view, std::string_view) -> mq_message;
auto dispatch(const mq_consumer_handler&, const mq_message&)
    -> cnetmod::task<std::expected<void, std::string>>;
auto consume_buffer(std::deque<mq_message>&, cnetmod::async_mutex&, std::size_t, mq_consumer_handler)
    -> cnetmod::task<std::expected<std::size_t, std::string>>;

/// Exponential-backoff retry wrapper for transient MQ network jitter.
/// Resets stale transport/channel state between attempts via on_reset().
template <typename T, typename OpFn, typename ResetFn>
[[nodiscard]] auto retry_on_jitter(
    cnetmod::io_context* io,
    int max_attempts,
    std::chrono::milliseconds base_delay,
    OpFn&& op,
    ResetFn&& on_reset) -> cnetmod::task<std::expected<T, std::string>>
{
    std::string last_error;
    for (int attempt = 0; attempt < max_attempts; ++attempt)
    {
        auto res = co_await op();
        if (res)
            co_return res;
        last_error = std::move(res.error());
        if constexpr (std::same_as<std::invoke_result_t<ResetFn&>, cnetmod::task<void>>)
            co_await on_reset();
        else
            on_reset();
        if (attempt + 1 < max_attempts && io != nullptr)
        {
            const auto delay = base_delay * (1 << std::min(attempt, 4));
            co_await cnetmod::async_sleep(*io, delay);
        }
    }
    co_return std::unexpected{std::move(last_error)};
}

auto make_amqp091(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>;

auto make_amqp10(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>;

auto make_kafka(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>;

auto make_mqtt(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>;

} // namespace cnetboot::framework::mq::detail
