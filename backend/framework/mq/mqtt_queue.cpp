module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;
import cnetmod.io.io_context;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;
#ifdef CNETMOD_HAS_PROTOCOL_MQTT
import cnetmod.protocol.mqtt;

namespace cnetboot::framework::mq {
namespace detail {
class mqtt_message_queue final : public message_queue
{
public:
    mqtt_message_queue(cnetmod::io_context& io, cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          client_{io}
    {
        auto receive = [inbox = inbox_, sequence = sequence_](const cnetmod::mqtt::publish_message& pm) {
            std::string raw(reinterpret_cast<const char*>(pm.payload.data()), pm.payload.size());
            const auto id = std::format("mqtt-{}", sequence->fetch_add(1, std::memory_order_relaxed) + 1);
            inbox->deliver(pm.topic, decode_envelope(id, pm.topic, raw));
        };
        client_.on_message(std::move(receive));
    }

    ~mqtt_message_queue() override
    {
        client_.close();
    }

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "mqtt";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override
    {
        if (message.topic.empty())
            co_return std::unexpected{"mq message topic must not be empty"};
        if (message.created_at_ms == 0)
            message.created_at_ms = cnetboot::framework::now_ms();

        const auto full_topic = topic_name(message.topic);
        const auto envelope = encode_envelope(message);

        co_return co_await retry_on_jitter<std::string>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<std::string, std::string>> {
                if (const auto ok = co_await ensure_connected(); !ok)
                    co_return std::unexpected{ok.error()};
                const auto res = co_await client_.publish(
                    full_topic,
                    envelope,
                    cnetmod::mqtt::qos::at_least_once);
                if (!res)
                    co_return std::unexpected{res.error()};
                co_return std::format(
                    "mqtt-{}-{}",
                    message.created_at_ms,
                    sequence_->fetch_add(1, std::memory_order_relaxed) + 1);
            },
            [this]() {
                client_.close();
                subscribed_topics_.clear();
            });
    }

    [[nodiscard]] auto consume_batch(
        std::string_view topic,
        std::size_t max_count,
        mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};

        const auto full_topic = topic_name(topic);
        const auto ready = co_await retry_on_jitter<bool>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<bool, std::string>> {
                if (const auto ok = co_await ensure_connected(); !ok)
                    co_return std::unexpected{ok.error()};
                if (!subscribed_topics_.contains(full_topic))
                {
                    const auto sub = co_await client_.subscribe(
                        full_topic,
                        cnetmod::mqtt::qos::at_least_once);
                    if (!sub)
                        co_return std::unexpected{sub.error()};
                    subscribed_topics_.insert(full_topic);
                }
                co_return true;
            },
            [this]() {
                client_.close();
                subscribed_topics_.clear();
            });
        if (!ready)
            co_return std::unexpected{ready.error()};

        std::deque<mq_message>* inbox;
        {
            co_await inbox_->gate.lock();
            cnetmod::async_lock_guard access{inbox_->gate, std::adopt_lock};
            inbox_->drain();
            inbox = &inbox_->queues[full_topic];
        }
        co_return co_await consume_buffer(*inbox, inbox_->gate, max_count, std::move(handler));
    }

private:
    [[nodiscard]] auto topic_name(std::string_view topic) const -> std::string
    {
        return std::format("{}/{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_connected() -> cnetmod::task<std::expected<void, std::string>>
    {
        if (client_.is_connected())
            co_return {};
        subscribed_topics_.clear();
        const auto ep = parse_broker_url(options_.broker_url, 1883);
        cnetmod::mqtt::connect_options opts;
        opts.host = ep.host;
        opts.port = ep.port;
        opts.tls = ep.tls;
        opts.client_id = options_.consumer_name.empty() ? "cnetboot" : options_.consumer_name;
        opts.username = options_.username;
        opts.password = options_.password;
        const auto res = co_await client_.connect(std::move(opts));
        if (!res)
            co_return std::unexpected{res.error()};
        co_return {};
    }

    cnetmod::io_context* io_{nullptr};
    cnetboot::framework::config::mq_options options_;
    cnetmod::mqtt::client client_;
    std::set<std::string, std::less<>> subscribed_topics_;
    using inbox_state = broker_inbox<mq_message>;
    std::shared_ptr<inbox_state> inbox_{std::make_shared<inbox_state>()};
    std::shared_ptr<std::atomic_uint64_t> sequence_{std::make_shared<std::atomic_uint64_t>(0)};
};

auto make_mqtt(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>
{
    return std::make_shared<mqtt_message_queue>(io, options);
}
} // namespace detail

} // namespace cnetboot::framework::mq
#endif
