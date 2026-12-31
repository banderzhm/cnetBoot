module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.cancel;
import cnetmod.coro.spawn;
import cnetmod.coro.task;
import cnetmod.coro.wait_group;
import cnetmod.io.io_context;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;
#ifdef CNETMOD_HAS_PROTOCOL_AMQP091
import cnetmod.protocol.amqp091;

namespace cnetboot::framework::mq {
namespace detail {
class amqp091_message_queue final : public message_queue
{
public:
    amqp091_message_queue(cnetmod::io_context& io, cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          state_{std::make_shared<client_state>(io)}
    {}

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

        const auto queue = queue_name(message.topic);
        const auto envelope = encode_envelope(message);
        const auto id = message.id.empty() ? std::format(
                                                 "amqp-{}-{}",
                                                 message.created_at_ms,
                                                 sequence_.fetch_add(1, std::memory_order_relaxed) + 1)
                                           : message.id;

        co_return co_await retry_on_jitter<std::string>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<std::string, std::string>> {
                if (const auto ok = co_await ensure_channel(); !ok)
                    co_return std::unexpected{ok.error()};
                if (const auto decl = co_await ensure_queue(queue); !decl)
                    co_return std::unexpected{decl.error()};

                std::vector<std::byte> body;
                body.reserve(envelope.size());
                for (const char ch : envelope)
                    body.push_back(static_cast<std::byte>(ch));

                cnetmod::amqp091::message msg;
                msg.body = std::move(body);
                msg.content_type = "application/json";
                msg.message_id = id;
                msg.durable = true;

                const auto pub = co_await channel_->async_publish(
                    {.exchange = "", .routing_key = queue},
                    std::move(msg));
                if (!pub)
                    co_return std::unexpected{pub.error().message};
                co_return id;
            },
            [this]() { reset_connection(); });
    }

    [[nodiscard]] auto consume_batch(
        std::string_view topic,
        std::size_t max_count,
        mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>> override
    {
        if (!handler || max_count == 0)
            co_return std::size_t{0};

        const auto queue = queue_name(topic);
        const auto topic_copy = std::string{topic};

        const auto ready = co_await retry_on_jitter<bool>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<bool, std::string>> {
                if (const auto ok = co_await ensure_channel(); !ok)
                    co_return std::unexpected{ok.error()};
                if (const auto decl = co_await ensure_queue(queue); !decl)
                    co_return std::unexpected{decl.error()};

                if (!subscribed_queues_.contains(queue))
                {
                    auto inbox = inbox_;
                    const auto tag = co_await channel_->async_consume_acknowledged(
                        {.queue = queue, .no_ack = false},
                        [inbox, queue, topic_copy](
                            const cnetmod::amqp091::delivery& d,
                            cnetmod::amqp091::delivery_acknowledgement ack) {
                            std::string raw(
                                reinterpret_cast<const char*>(d.message.body.data()),
                                d.message.body.size());
                            const auto id = d.message.message_id.empty() ? std::to_string(d.delivery_tag)
                                                                         : d.message.message_id;
                            inbox->deliver(
                                queue,
                                pending_delivery{
                                    .msg = decode_envelope(id, topic_copy, raw),
                                    .ack = std::move(ack),
                                });
                        });
                    if (!tag)
                        co_return std::unexpected{tag.error().message};
                    subscribed_queues_.insert(queue);
                }
                co_return true;
            },
            [this]() { reset_connection(); });
        if (!ready)
            co_return std::unexpected{ready.error()};

        std::vector<pending_delivery> batch;
        {
            co_await inbox_->gate.lock();
            cnetmod::async_lock_guard access{inbox_->gate, std::adopt_lock};
            inbox_->drain();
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
            const auto handled = co_await dispatch(handler, item.msg);
            const auto confirmed = handled ? co_await item.ack.ack(false)
                                           : co_await item.ack.nack(true, false);
            if (!confirmed)
            {
                reset_connection();
                co_return std::unexpected{"AMQP 0.9.1 delivery confirmation failed"};
            }
            if (handled)
                ++acked;
        }
        co_return acked;
    }

private:
    struct pending_delivery
    {
        mq_message msg;
        cnetmod::amqp091::delivery_acknowledgement ack;
    };

    using inbox_state = broker_inbox<pending_delivery>;

    struct client_state
    {
        explicit client_state(cnetmod::io_context& io)
            : client{io}
        {}
        cnetmod::amqp091::amqp091_client client;
        cnetmod::cancel_token pump_cancel;
    };

    void reset_connection()
    {
        if (state_)
            state_->pump_cancel.cancel();
        channel_.reset();
        declared_queues_.clear();
        subscribed_queues_.clear();
        pump_started_ = false;
        state_ = std::make_shared<client_state>(*io_);
    }

    [[nodiscard]] auto queue_name(std::string_view topic) const -> std::string
    {
        return std::format("{}.{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_channel() -> cnetmod::task<std::expected<void, std::string>>
    {
        if (channel_ && channel_->is_open() &&
            state_->client.state() == cnetmod::amqp091::connection_state::open)
        {
            co_return {};
        }

        if (pump_started_)
            reset_connection();

        const auto ep = parse_broker_url(options_.broker_url, 5672);
        cnetmod::amqp091::connection_options conn_opts;
        conn_opts.endpoint.host = ep.host;
        conn_opts.endpoint.port = ep.port;
        conn_opts.endpoint.tls.enabled = ep.tls;
        conn_opts.virtual_host = options_.vhost.empty() ? "/" : options_.vhost;
        conn_opts.credentials.username = options_.username.empty() ? "guest" : options_.username;
        conn_opts.credentials.password = options_.password.empty() ? "guest" : options_.password;
        conn_opts.automatic_recovery = true;

        const auto connected = co_await state_->client.async_connect(std::move(conn_opts));
        if (!connected)
            co_return std::unexpected{connected.error().message};

        pump_started_ = true;
        auto st = state_;
        auto ready_wg = std::make_shared<cnetmod::async_wait_group>();
        ready_wg->add();
        cnetmod::spawn(
            *io_,
            [](std::shared_ptr<client_state> s,
                std::shared_ptr<cnetmod::async_wait_group> wg) -> cnetmod::task<void> {
                bool notified = false;
                auto notify = [&]() {
                    if (!notified)
                    {
                        notified = true;
                        wg->done();
                    }
                };
                if (auto conn = s->client.connection())
                {
                    (void)co_await conn->async_run_session(s->pump_cancel, notify);
                }
                notify();
            }(std::move(st), ready_wg));
        co_await ready_wg->wait();

        auto ch = co_await state_->client.async_open_channel();
        if (!ch)
            co_return std::unexpected{ch.error().message};
        channel_ = std::move(*ch);
        if (const auto conf = co_await channel_->async_enable_confirms(); !conf)
            co_return std::unexpected{conf.error().message};
        co_return {};
    }

    [[nodiscard]] auto ensure_queue(const std::string& queue)
        -> cnetmod::task<std::expected<void, std::string>>
    {
        if (declared_queues_.contains(queue))
            co_return {};
        const auto res = co_await channel_->async_declare_queue({.name = queue, .durable = true});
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

auto make_amqp091(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>
{
    return std::make_shared<amqp091_message_queue>(io, options);
}
} // namespace detail

} // namespace cnetboot::framework::mq
#endif
