module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.task;
import cnetmod.coro.timer;
import cnetmod.io.io_context;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;
#ifdef CNETMOD_HAS_PROTOCOL_KAFKA
import cnetmod.protocol.kafka;

namespace cnetboot::framework::mq {
namespace detail {
class kafka_message_queue final : public message_queue
{
public:
    kafka_message_queue(cnetmod::io_context& io,
        cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          facade_{std::make_unique<cnetmod::kafka::client_facade>(
              io, build_kafka_options(options_))}
    {
    }

    ~kafka_message_queue() override
    {
        if (facade_)
            facade_->close();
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

        const auto full_topic = topic_name(message.topic);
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

        std::string last_err;
        for (int attempt = 0; attempt < 15; ++attempt)
        {
            if (const auto ok = co_await ensure_connected(); !ok)
            {
                last_err = ok.error();
                reset_connection();
                co_await cnetmod::async_sleep(*io_, std::chrono::milliseconds{250});
                continue;
            }
            (void)co_await facade_->refresh_metadata({full_topic});
            if (!producer_)
            {
                cnetmod::kafka::producer_options p_opts;
                p_opts.idempotent = false;
                auto prod = facade_->make_producer(std::move(p_opts));
                if (!prod)
                {
                    last_err = prod.error().message;
                    co_await cnetmod::async_sleep(*io_, std::chrono::milliseconds{200});
                    continue;
                }
                producer_.emplace(std::move(*prod));
            }
            const auto sent = co_await producer_->send(full_topic, build_record());
            if (sent)
            {
                co_return std::format("{}:{}:{}", sent->target.topic,
                    sent->target.partition, sent->offset);
            }
            last_err = sent.error().message;
            if (last_err.find("metadata") == std::string::npos)
                reset_connection();
            co_await cnetmod::async_sleep(*io_, std::chrono::milliseconds{250});
        }
        co_return std::unexpected{last_err};
    }

    [[nodiscard]] auto consume_batch(std::string_view topic,
        std::size_t max_count, mq_consumer_handler handler)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};

        const auto full_topic = topic_name(topic);

        if (consumer_ && subscribed_ != full_topic)
        {
            // Leave the group before replacing the assignment. Unconfirmed
            // records resume from the committed offset on the next subscription.
            const auto closed = co_await consumer_->close();
            consumer_.reset();
            pending_.clear();
            if (!closed)
                co_return std::unexpected{"Kafka unsubscribe failed: " + closed.error().message};
        }
        if (pending_.empty())
        {
            auto polled = co_await retry_on_jitter<std::vector<cnetmod::kafka::consumed_record>>(
                io_, 4, std::chrono::milliseconds{250},
                [&]() -> cnetmod::task<std::expected<std::vector<cnetmod::kafka::consumed_record>, std::string>>
                {
                    if (const auto ok = co_await ensure_connected(); !ok)
                        co_return std::unexpected{ok.error()};
                    if (!consumer_)
                    {
                        cnetmod::kafka::consumer_options c_opts;
                        c_opts.group_id = options_.consumer_group;
                        c_opts.max_poll_records = max_count;
                        c_opts.auto_offset_reset = cnetmod::kafka::offset_reset_policy::earliest;
                        c_opts.enable_auto_commit = false;
                        auto cons = facade_->make_consumer(std::move(c_opts));
                        if (!cons)
                            co_return std::unexpected{cons.error().message};
                        const auto sub = co_await cons->subscribe({full_topic});
                        if (!sub)
                            co_return std::unexpected{sub.error().message};
                        consumer_.emplace(std::move(*cons));
                        subscribed_ = full_topic;
                    }
                    auto records = co_await consumer_->poll();
                    if (!records)
                        co_return std::unexpected{records.error().message};
                    co_return std::move(*records);
                },
                [this]() { reset_connection(); });
            if (!polled)
                co_return std::unexpected{polled.error()};

            for (auto& record : *polled) pending_.push_back(std::move(record));
        }

        std::size_t acked = 0;
        while (!pending_.empty() && acked < max_count)
        {
            const auto& rec = pending_.front();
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
            const auto handled = co_await dispatch(handler, msg);
            if (!handled) break;
            if (const auto committed = co_await consumer_->commit(rec); !committed)
            {
                reset_connection();
                co_return std::unexpected{"Kafka commit failed: " + committed.error().message};
            }
            pending_.pop_front();
            ++acked;
        }
        co_return acked;
    }

private:
    void reset_connection()
    {
        producer_.reset();
        consumer_.reset();
        pending_.clear();
        if (facade_)
            facade_->close();
        facade_ = std::make_unique<cnetmod::kafka::client_facade>(
            *io_, build_kafka_options(options_));
        connected_ = false;
    }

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
        const auto res = co_await facade_->connect();
        if (!res)
            co_return std::unexpected{res.error().message};
        connected_ = true;
        co_return {};
    }

    cnetmod::io_context* io_{nullptr};
    cnetboot::framework::config::mq_options options_;
    std::unique_ptr<cnetmod::kafka::client_facade> facade_;
    std::optional<cnetmod::kafka::producer> producer_;
    std::optional<cnetmod::kafka::consumer> consumer_;
    std::string subscribed_;
    std::deque<cnetmod::kafka::consumed_record> pending_;
    bool connected_{false};
};

auto make_kafka(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>
{
    return std::make_shared<kafka_message_queue>(io, options);
}
} // namespace detail

} // namespace cnetboot::framework::mq
#endif
