module;

#include <cnetmod/config.hpp>

module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.cancel;
import cnetmod.coro.spawn;
import cnetmod.coro.task;
import cnetmod.coro.timer;
import cnetmod.io.io_context;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.time;
#ifdef CNETMOD_HAS_PROTOCOL_AMQP10
import cnetmod.protocol.amqp10;

namespace cnetboot::framework::mq {
namespace detail {
class amqp10_message_queue final : public message_queue
{
public:
    amqp10_message_queue(cnetmod::io_context& io, cnetboot::framework::config::mq_options options) noexcept
        : io_{&io},
          options_{std::move(options)},
          client_{std::make_unique<cnetmod::amqp10::client>(io)}
    {}

    ~amqp10_message_queue() override
    {
        cancel_.cancel();
    }

    [[nodiscard]] auto backend_name() const noexcept -> std::string_view override
    {
        return "amqp10";
    }

    [[nodiscard]] auto publish(mq_message message)
        -> cnetmod::task<std::expected<std::string, std::string>> override
    {
        if (message.topic.empty())
            co_return std::unexpected{"mq message topic must not be empty"};
        if (message.created_at_ms == 0)
            message.created_at_ms = cnetboot::framework::now_ms();

        const auto addr = address_for(message.topic);
        const auto envelope = encode_envelope(message);
        const auto id = message.id.empty() ? std::format(
                                                 "amqp10-{}-{}",
                                                 message.created_at_ms,
                                                 sequence_.fetch_add(1, std::memory_order_relaxed) + 1)
                                           : message.id;

        co_return co_await retry_on_jitter<std::string>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<std::string, std::string>> {
                if (const auto ok = co_await ensure_session(); !ok)
                    co_return std::unexpected{ok.error()};

                auto sender_it = senders_.find(addr);
                if (sender_it == senders_.end())
                {
                    cnetmod::amqp10::sender_options s_opts;
                    s_opts.name = std::format("cnetboot-tx-{}", addr);
                    s_opts.target_terminus.address = addr;
                    auto sender = session_->make_sender(std::move(s_opts));
                    if (!sender)
                        co_return std::unexpected{sender.error().message};
                    if (const auto attached = co_await sender->attach(cancel_); !attached)
                        co_return std::unexpected{attached.error().message};
                    sender_it = senders_.emplace(addr, std::move(*sender)).first;
                }

                cnetmod::amqp10::binary payload;
                payload.reserve(envelope.size());
                for (const char ch : envelope)
                    payload.push_back(static_cast<std::byte>(ch));

                cnetmod::amqp10::message msg;
                msg.header = cnetmod::amqp10::header_section{.durable = true};
                msg.properties = cnetmod::amqp10::properties_section{
                    .message_id = cnetmod::amqp10::value{id},
                    .content_type = "application/json",
                };
                msg.body = std::move(payload);

                const auto sent = co_await sender_it->second.send(msg, {}, cancel_);
                if (!sent)
                    co_return std::unexpected{sent.error().message};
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

        const auto addr = address_for(topic);

        const auto ready = co_await retry_on_jitter<bool>(
            io_,
            4,
            std::chrono::milliseconds{250},
            [&]() -> cnetmod::task<std::expected<bool, std::string>> {
                if (const auto ok = co_await ensure_session(); !ok)
                    co_return std::unexpected{ok.error()};
                if (!receivers_.contains(addr))
                {
                    cnetmod::amqp10::receiver_options r_opts;
                    r_opts.name = std::format("cnetboot-rx-{}", addr);
                    r_opts.source_terminus.address = addr;
                    auto receiver = session_->make_receiver(std::move(r_opts));
                    if (!receiver)
                        co_return std::unexpected{receiver.error().message};
                    const auto credit = static_cast<std::uint32_t>(std::max<std::size_t>(max_count, 16));
                    if (const auto attached = co_await receiver->attach(credit, cancel_); !attached)
                        co_return std::unexpected{attached.error().message};
                    receivers_.emplace(addr, std::move(*receiver));
                }
                co_return true;
            },
            [this]() { reset_connection(); });
        if (!ready)
            co_return std::unexpected{ready.error()};

        auto& rx = receivers_.at(addr);
        std::size_t acked = 0;
        for (std::size_t i = 0; i < max_count; ++i)
        {
            cnetmod::cancel_token recv_cancel;
            auto timer_done = std::make_shared<std::atomic<bool>>(false);
            cnetmod::spawn(
                *io_,
                [](cnetmod::io_context* ctx,
                    cnetmod::cancel_token* tok,
                    std::shared_ptr<std::atomic<bool>> done) -> cnetmod::task<void> {
                    co_await cnetmod::async_sleep(*ctx, std::chrono::milliseconds{250});
                    if (!done->load(std::memory_order_acquire))
                        tok->cancel();
                }(io_, &recv_cancel, timer_done));

            auto received = co_await rx.receive(recv_cancel);
            timer_done->store(true, std::memory_order_release);
            if (!received)
            {
                if (recv_cancel.is_cancelled())
                    break; // No more messages ready within poll window
                reset_connection();
                co_return std::unexpected{received.error().message};
            }

            std::string raw;
            if (const auto* bin = std::get_if<cnetmod::amqp10::binary>(&received->payload.body))
            {
                raw.assign(reinterpret_cast<const char*>(bin->data()), bin->size());
            }
            const auto id = std::format("amqp10-{}", received->delivery_id);
            const auto msg = decode_envelope(id, topic, raw);
            const auto handled = co_await dispatch(handler, msg);
            cnetmod::amqp10::delivery_outcome outcome{
                .kind = handled ? cnetmod::amqp10::outcome_kind::accepted
                                : cnetmod::amqp10::outcome_kind::released,
            };
            if (const auto settled = co_await rx.settle(received->delivery_id, outcome, cancel_); !settled)
            {
                reset_connection();
                co_return std::unexpected{"AMQP 1.0 delivery settlement failed"};
            }
            if (handled)
                ++acked;
        }
        co_return acked;
    }

private:
    void reset_connection()
    {
        senders_.clear();
        receivers_.clear();
        session_.reset();
        client_ = std::make_unique<cnetmod::amqp10::client>(*io_);
    }

    [[nodiscard]] auto address_for(std::string_view topic) const -> std::string
    {
        if (topic.starts_with('/'))
            return std::string{topic};
        return std::format("/queues/{}.{}", options_.topic_prefix, topic);
    }

    [[nodiscard]] auto ensure_session() -> cnetmod::task<std::expected<void, std::string>>
    {
        if (session_ && client_ && client_->state() == cnetmod::amqp10::connection_state::opened)
        {
            co_return {};
        }

        reset_connection();

        const auto ep = parse_broker_url(options_.broker_url, 5672);
        cnetmod::amqp10::client_options opts;
        opts.endpoint.host = ep.host;
        opts.endpoint.port = ep.port;
        opts.endpoint.tls.enabled = ep.tls;
        opts.container_id = options_.consumer_name.empty() ? "cnetboot" : options_.consumer_name;
        opts.hostname = ep.host;
        opts.credentials.username = options_.username.empty() ? "guest" : options_.username;
        opts.credentials.password = options_.password.empty() ? "guest" : options_.password;
        opts.recover_sessions = true;

        const auto connected = co_await client_->connect(std::move(opts), cancel_);
        if (!connected)
            co_return std::unexpected{connected.error().message};

        auto sess = client_->make_session();
        if (!sess)
            co_return std::unexpected{sess.error().message};
        if (const auto begun = co_await sess->begin(cancel_); !begun)
            co_return std::unexpected{begun.error().message};
        session_.emplace(std::move(*sess));
        co_return {};
    }

    cnetmod::io_context* io_{nullptr};
    cnetboot::framework::config::mq_options options_;
    std::unique_ptr<cnetmod::amqp10::client> client_;
    std::optional<cnetmod::amqp10::session> session_;
    std::map<std::string, cnetmod::amqp10::sender_link, std::less<>> senders_;
    std::map<std::string, cnetmod::amqp10::receiver_link, std::less<>> receivers_;
    cnetmod::cancel_token cancel_;
    std::atomic<std::uint64_t> sequence_{0};
};

auto make_amqp10(cnetmod::io_context& io, const cnetboot::framework::config::mq_options& options)
    -> std::shared_ptr<message_queue>
{
    return std::make_shared<amqp10_message_queue>(io, options);
}
} // namespace detail

} // namespace cnetboot::framework::mq
#endif
