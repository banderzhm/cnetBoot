module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.cancel;
import cnetmod.coro.spawn;
import cnetmod.coro.task;
import cnetmod.coro.timer;
import cnetmod.coro.wait_group;
import cnetmod.io.io_context;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;

#ifdef CNETMOD_HAS_PROTOCOL_AMQP091
import cnetmod.protocol.amqp091;
#endif
#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
import cnetmod.protocol.kafka;
#endif
#ifdef CNETMOD_HAS_PROTOCOL_MQTT
import cnetmod.protocol.mqtt;
#endif

namespace cnetboot::framework::mq {
namespace {

struct parsed_broker
{
    std::string host{"127.0.0.1"};
    std::uint16_t port{0};
    bool tls{false};
};

[[nodiscard]] auto parse_broker_url(std::string_view url, std::uint16_t default_port)
    -> parsed_broker
{
    parsed_broker out{.port = default_port};
    if (const auto pos = url.find("://"); pos != std::string_view::npos)
    {
        const auto scheme = url.substr(0, pos);
        out.tls = (scheme == "amqps" || scheme == "mqtts" || scheme == "ssl" || scheme == "tls");
        url.remove_prefix(pos + 3);
    }
    if (const auto slash = url.find('/'); slash != std::string_view::npos)
        url = url.substr(0, slash);
    if (const auto at = url.rfind('@'); at != std::string_view::npos)
        url.remove_prefix(at + 1);
    if (const auto colon = url.rfind(':'); colon != std::string_view::npos)
    {
        out.host = std::string{url.substr(0, colon)};
        const auto port_sv = url.substr(colon + 1);
        unsigned p = 0;
        const auto [ptr, ec] = std::from_chars(
            port_sv.data(), port_sv.data() + port_sv.size(), p);
        if (ec == std::errc{} && ptr == port_sv.data() + port_sv.size() && p > 0 && p <= 65535)
            out.port = static_cast<std::uint16_t>(p);
    }
    else if (!url.empty())
    {
        out.host = std::string{url};
    }
    return out;
}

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

#ifdef CNETMOD_HAS_PROTOCOL_AMQP091
class amqp091_message_queue final : public message_queue
{
public:
    amqp091_message_queue(cnetmod::io_context& io,
        cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          state_{std::make_shared<client_state>(io)}
    {
    }

    ~amqp091_message_queue() override
    {
        if (state_)
            state_->pump_cancel.cancel();
    }

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "amqp";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override
    {
        if (message.topic.empty())
            co_return std::unexpected{"mq message topic must not be empty"};
        if (message.created_at_ms == 0)
            message.created_at_ms = cnetboot::framework::now_ms();
        if (const auto ok = co_await ensure_channel(); !ok)
            co_return std::unexpected{ok.error()};

        const auto queue = queue_name(message.topic);
        if (const auto decl = co_await ensure_queue(queue); !decl)
            co_return std::unexpected{decl.error()};

        const auto envelope = encode_envelope(message);
        std::vector<std::byte> body;
        body.reserve(envelope.size());
        for (const char ch : envelope)
            body.push_back(static_cast<std::byte>(ch));

        const auto id = message.id.empty()
            ? std::format("amqp-{}-{}", message.created_at_ms,
                sequence_.fetch_add(1, std::memory_order_relaxed) + 1)
            : message.id;

        cnetmod::amqp091::message msg;
        msg.body = std::move(body);
        msg.content_type = "application/json";
        msg.message_id = id;
        msg.durable = true;

        const auto pub = co_await channel_->async_publish(
            {.exchange = "", .routing_key = queue}, std::move(msg));
        if (!pub)
            co_return std::unexpected{pub.error().message};
        co_return id;
    }

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};
        if (const auto ok = co_await ensure_channel(); !ok)
            co_return std::unexpected{ok.error()};

        const auto queue = queue_name(topic);
        if (const auto decl = co_await ensure_queue(queue); !decl)
            co_return std::unexpected{decl.error()};

        if (!subscribed_queues_.contains(queue))
        {
            const auto topic_copy = std::string{topic};
            auto inbox = inbox_;
            const auto tag = co_await channel_->async_consume_acknowledged(
                {.queue = queue, .no_ack = false},
                [inbox, queue, topic_copy](const cnetmod::amqp091::delivery& d,
                    cnetmod::amqp091::delivery_acknowledgement ack)
                {
                    std::string raw(
                        reinterpret_cast<const char*>(d.message.body.data()),
                        d.message.body.size());
                    const auto id = d.message.message_id.empty()
                        ? std::to_string(d.delivery_tag)
                        : d.message.message_id;
                    std::lock_guard lock{inbox->mutex};
                    inbox->queues[queue].push_back({
                        .msg = decode_envelope(id, topic_copy, raw),
                        .ack = std::move(ack),
                    });
                });
            if (!tag)
                co_return std::unexpected{tag.error().message};
            subscribed_queues_.insert(queue);
        }

        std::vector<pending_delivery> batch;
        {
            std::lock_guard lock{inbox_->mutex};
            auto& q = inbox_->queues[queue];
            while (!q.empty() && batch.size() < max_count)
            {
                batch.push_back(std::move(q.front()));
                q.pop_front();
            }
        }

        std::size_t acked = 0;
        for (auto& item : batch)
        {
            const auto handled = co_await handler(item.msg);
            if (handled)
            {
                (void)co_await item.ack.ack(false);
                ++acked;
            }
            else
            {
                (void)co_await item.ack.nack(true, false);
            }
        }
        co_return acked;
    }

private:
    struct pending_delivery
    {
        mq_message msg;
        cnetmod::amqp091::delivery_acknowledgement ack;
    };

    struct inbox_state
    {
        std::mutex mutex;
        std::map<std::string, std::deque<pending_delivery>, std::less<>> queues;
    };

    struct client_state
    {
        explicit client_state(cnetmod::io_context& io) : client{io} {}
        cnetmod::amqp091::amqp091_client client;
        cnetmod::cancel_token pump_cancel;
    };

    [[nodiscard]] auto queue_name(std::string_view topic) const -> std::string
    {
        return std::format("{}.{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_channel()
        -> cnetmod::task<std::expected<void, std::string>>
    {
        if (channel_ && channel_->is_open())
            co_return {};

        const auto ep = parse_broker_url(options_.broker_url, 5672);
        cnetmod::amqp091::connection_options conn_opts;
        conn_opts.endpoint.host = ep.host;
        conn_opts.endpoint.port = ep.port;
        conn_opts.endpoint.tls.enabled = ep.tls;
        conn_opts.virtual_host = options_.vhost.empty() ? "/" : options_.vhost;
        conn_opts.credentials.username = options_.username.empty() ? "guest" : options_.username;
        conn_opts.credentials.password = options_.password.empty() ? "guest" : options_.password;

        const auto connected = co_await state_->client.async_connect(std::move(conn_opts));
        if (!connected)
            co_return std::unexpected{connected.error().message};

        if (!pump_started_)
        {
            pump_started_ = true;
            auto st = state_;
            auto ready_wg = std::make_shared<cnetmod::async_wait_group>();
            ready_wg->add();
            cnetmod::spawn(*io_, [](std::shared_ptr<client_state> s,
                std::shared_ptr<cnetmod::async_wait_group> wg) -> cnetmod::task<void>
            {
                bool notified = false;
                auto notify = [&]() {
                    if (!notified) { notified = true; wg->done(); }
                };
                if (auto conn = s->client.connection())
                {
                    (void)co_await conn->async_run_session(s->pump_cancel, notify);
                }
                notify();
            }(std::move(st), ready_wg));
            co_await ready_wg->wait();
        }

        auto ch = co_await state_->client.async_open_channel();
        if (!ch)
            co_return std::unexpected{ch.error().message};
        channel_ = std::move(*ch);
        co_return {};
    }

    [[nodiscard]] auto ensure_queue(const std::string& queue)
        -> cnetmod::task<std::expected<void, std::string>>
    {
        if (declared_queues_.contains(queue))
            co_return {};
        const auto res = co_await channel_->async_declare_queue(
            {.name = queue, .durable = true});
        if (!res)
            co_return std::unexpected{res.error().message};
        declared_queues_.insert(queue);
        co_return {};
    }

    cnetmod::io_context* io_{nullptr};
    cnetboot::framework::config::mq_options options_;
    std::shared_ptr<client_state> state_;
    std::shared_ptr<cnetmod::amqp091::logical_channel> channel_;
    bool pump_started_{false};
    std::set<std::string, std::less<>> declared_queues_;
    std::set<std::string, std::less<>> subscribed_queues_;
    std::shared_ptr<inbox_state> inbox_{std::make_shared<inbox_state>()};
    std::atomic<std::uint64_t> sequence_{0};
};
#endif

#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
class kafka_message_queue final : public message_queue
{
public:
    kafka_message_queue(cnetmod::io_context& io,
        cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          facade_{io, build_kafka_options(options_)}
    {
    }

    ~kafka_message_queue() override
    {
        facade_.close();
    }

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "kafka";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override
    {
        if (message.topic.empty())
            co_return std::unexpected{"mq message topic must not be empty"};
        if (message.created_at_ms == 0)
            message.created_at_ms = cnetboot::framework::now_ms();
        if (const auto ok = co_await ensure_connected(); !ok)
            co_return std::unexpected{ok.error()};

        const auto full_topic = topic_name(message.topic);
        if (const auto meta = co_await facade_.refresh_metadata({full_topic}); !meta)
            co_return std::unexpected{meta.error().message};

        if (!producer_)
        {
            cnetmod::kafka::producer_options p_opts;
            p_opts.idempotent = false;
            auto prod = facade_.make_producer(std::move(p_opts));
            if (!prod)
                co_return std::unexpected{prod.error().message};
            producer_.emplace(std::move(*prod));
        }

        const auto envelope = encode_envelope(message);

        auto build_record = [&]() -> cnetmod::kafka::record {
            cnetmod::kafka::record rec;
            if (!message.tenant_id.empty())
            {
                cnetmod::kafka::bytes key_bytes;
                key_bytes.reserve(message.tenant_id.size());
                for (const char ch : message.tenant_id)
                    key_bytes.push_back(static_cast<std::byte>(ch));
                rec.key = std::move(key_bytes);
            }
            cnetmod::kafka::bytes val_bytes;
            val_bytes.reserve(envelope.size());
            for (const char ch : envelope)
                val_bytes.push_back(static_cast<std::byte>(ch));
            rec.value = std::move(val_bytes);
            return rec;
        };

        std::string last_send_err;
        for (int attempt = 0; attempt < 15; ++attempt)
        {
            const auto sent = co_await producer_->send(full_topic, build_record());
            if (sent)
            {
                co_return std::format("{}:{}:{}", sent->target.topic,
                    sent->target.partition, sent->offset);
            }
            last_send_err = sent.error().message;
            co_await cnetmod::async_sleep(*io_, std::chrono::milliseconds{200});
            (void)co_await facade_.refresh_metadata({full_topic});
        }
        co_return std::unexpected{last_send_err};
    }

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};
        if (const auto ok = co_await ensure_connected(); !ok)
            co_return std::unexpected{ok.error()};

        const auto full_topic = topic_name(topic);
        if (!consumer_)
        {
            cnetmod::kafka::consumer_options c_opts;
            c_opts.group_id = options_.consumer_group;
            c_opts.max_poll_records = max_count;
            c_opts.auto_offset_reset = cnetmod::kafka::offset_reset_policy::earliest;
            c_opts.enable_auto_commit = false;
            auto cons = facade_.make_consumer(std::move(c_opts));
            if (!cons)
                co_return std::unexpected{cons.error().message};
            consumer_.emplace(std::move(*cons));
            const auto sub = co_await consumer_->subscribe({full_topic});
            if (!sub)
                co_return std::unexpected{sub.error().message};
        }

        const auto polled = co_await consumer_->poll();
        if (!polled)
            co_return std::unexpected{polled.error().message};

        std::size_t acked = 0;
        for (const auto& rec : *polled)
        {
            if (acked >= max_count)
                break;
            std::string raw;
            if (rec.value)
            {
                raw.assign(
                    reinterpret_cast<const char*>(rec.value->data()),
                    rec.value->size());
            }
            const auto id = std::format("{}:{}:{}",
                rec.source.topic, rec.source.partition, rec.offset);
            const auto msg = decode_envelope(id, topic, raw);
            const auto handled = co_await handler(msg);
            if (handled)
            {
                (void)co_await consumer_->commit(rec);
                ++acked;
            }
        }
        co_return acked;
    }

private:
    [[nodiscard]] static auto build_kafka_options(
        const cnetboot::framework::config::mq_options& opts)
        -> cnetmod::kafka::client_options
    {
        const auto ep = parse_broker_url(opts.broker_url, 9092);
        cnetmod::kafka::client_options k_opts;
        k_opts.client_id = opts.consumer_name.empty() ? "cnetboot" : opts.consumer_name;
        cnetmod::kafka::client_endpoint broker;
        broker.host = ep.host;
        broker.port = ep.port;
        broker.tls.enabled = ep.tls;
        k_opts.bootstrap_servers.push_back(std::move(broker));
        return k_opts;
    }

    [[nodiscard]] auto topic_name(std::string_view topic) const -> std::string
    {
        return std::format("{}-{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_connected()
        -> cnetmod::task<std::expected<void, std::string>>
    {
        if (connected_)
            co_return {};
        const auto res = co_await facade_.connect();
        if (!res)
            co_return std::unexpected{res.error().message};
        connected_ = true;
        co_return {};
    }

    cnetmod::io_context* io_{nullptr};
    cnetboot::framework::config::mq_options options_;
    cnetmod::kafka::client_facade facade_;
    std::optional<cnetmod::kafka::producer> producer_;
    std::optional<cnetmod::kafka::consumer> consumer_;
    bool connected_{false};
};
#endif

#ifdef CNETMOD_HAS_PROTOCOL_MQTT
class mqtt_message_queue final : public message_queue
{
public:
    mqtt_message_queue(cnetmod::io_context& io,
        cnetboot::framework::config::mq_options options) noexcept
        : options_{std::move(options)},
          client_{io}
    {
        client_.on_message([this](const cnetmod::mqtt::publish_message& pm) {
            std::string raw(
                reinterpret_cast<const char*>(pm.payload.data()),
                pm.payload.size());
            const auto id = std::format("mqtt-{}",
                sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
            std::lock_guard lock{inbox_mutex_};
            inbox_[pm.topic].push_back(decode_envelope(id, pm.topic, raw));
        });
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
        if (const auto ok = co_await ensure_connected(); !ok)
            co_return std::unexpected{ok.error()};

        const auto full_topic = topic_name(message.topic);
        const auto envelope = encode_envelope(message);
        const auto res = co_await client_.publish(
            full_topic, envelope, cnetmod::mqtt::qos::at_least_once);
        if (!res)
            co_return std::unexpected{res.error()};
        co_return std::format("mqtt-{}-{}", message.created_at_ms,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};
        if (const auto ok = co_await ensure_connected(); !ok)
            co_return std::unexpected{ok.error()};

        const auto full_topic = topic_name(topic);
        if (!subscribed_topics_.contains(full_topic))
        {
            const auto sub = co_await client_.subscribe(
                full_topic, cnetmod::mqtt::qos::at_least_once);
            if (!sub)
                co_return std::unexpected{sub.error()};
            subscribed_topics_.insert(full_topic);
        }

        std::vector<mq_message> batch;
        {
            std::lock_guard lock{inbox_mutex_};
            auto& q = inbox_[full_topic];
            while (!q.empty() && batch.size() < max_count)
            {
                batch.push_back(std::move(q.front()));
                q.pop_front();
            }
        }

        std::size_t acked = 0;
        for (const auto& msg : batch)
        {
            if (const auto handled = co_await handler(msg); handled)
                ++acked;
        }
        co_return acked;
    }

private:
    [[nodiscard]] auto topic_name(std::string_view topic) const -> std::string
    {
        return std::format("{}/{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_connected()
        -> cnetmod::task<std::expected<void, std::string>>
    {
        if (client_.is_connected())
            co_return {};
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

    cnetboot::framework::config::mq_options options_;
    cnetmod::mqtt::client client_;
    std::set<std::string, std::less<>> subscribed_topics_;
    std::mutex inbox_mutex_;
    std::map<std::string, std::deque<mq_message>, std::less<>> inbox_;
    std::atomic<std::uint64_t> sequence_{0};
};
#endif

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
    cnetmod::redis::redis_template* redis, cnetmod::io_context* io)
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
        if (!io)
            return std::unexpected{"mq.backend=amqp requires an active io_context"};
        return std::make_shared<amqp091_message_queue>(*io, options);
#else
        return std::unexpected{
            "mq.backend=amqp requires cnetmod built with -DCNETMOD_ENABLE_AMQP091=ON"};
#endif
    }
    if (options.backend == "kafka")
    {
#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
        if (!io)
            return std::unexpected{"mq.backend=kafka requires an active io_context"};
        return std::make_shared<kafka_message_queue>(*io, options);
#else
        return std::unexpected{
            "mq.backend=kafka requires cnetmod built with -DCNETMOD_ENABLE_KAFKA=ON"};
#endif
    }
    if (options.backend == "mqtt")
    {
#ifdef CNETMOD_HAS_PROTOCOL_MQTT
        if (!io)
            return std::unexpected{"mq.backend=mqtt requires an active io_context"};
        return std::make_shared<mqtt_message_queue>(*io, options);
#else
        return std::unexpected{
            "mq.backend=mqtt requires cnetmod built with -DCNETMOD_ENABLE_MQTT=ON"};
#endif
    }
    return std::unexpected{std::format("unsupported mq.backend '{}'", options.backend)};
}

} // namespace cnetboot::framework::mq
