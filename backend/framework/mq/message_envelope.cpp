module cnetboot.framework.mq.message_queue;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;
import cnetmod.json;

namespace cnetboot::framework::mq {
namespace detail {
[[nodiscard]] auto parse_broker_url(std::string_view url, std::uint16_t default_port) -> parsed_broker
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
        const auto [ptr, ec] = std::from_chars(port_sv.data(), port_sv.data() + port_sv.size(), p);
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
        {"outbox_id", msg.outbox_id},
    });
    return cnetmod::json::write_document(doc).value_or("{}");
}

[[nodiscard]] auto decode_envelope(std::string_view id, std::string_view topic, std::string_view raw)
    -> mq_message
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
        out.outbox_id = cnetmod::json::value_or(*doc, "outbox_id", std::int64_t{0});
        out.created_at_ms = cnetmod::json::value_or(*doc, "created_at_ms", std::int64_t{0});
    }
    return out;
}

auto dispatch(const mq_consumer_handler& handler, const mq_message& msg)
    -> cnetmod::task<std::expected<void, std::string>>
{
    try
    {
        co_return co_await handler(msg);
    }
    catch (const std::exception& e)
    {
        co_return std::unexpected{std::string{e.what()}};
    }
    catch (...)
    {
        co_return std::unexpected{"message handler threw"};
    }
}

auto consume_buffer(
    std::deque<mq_message>& queue,
    cnetmod::async_mutex& gate,
    std::size_t max_count,
    mq_consumer_handler handler) -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    std::vector<mq_message> batch;
    {
        co_await gate.lock();
        cnetmod::async_lock_guard access{gate, std::adopt_lock};
        while (!queue.empty() && batch.size() < max_count)
        {
            batch.push_back(std::move(queue.front()));
            queue.pop_front();
        }
    }
    std::size_t acked = 0;
    std::vector<mq_message> failed;
    for (auto& msg : batch)
    {
        if (co_await dispatch(handler, msg))
            ++acked;
        else
            failed.push_back(std::move(msg));
    }
    if (!failed.empty())
    {
        co_await gate.lock();
        cnetmod::async_lock_guard access{gate, std::adopt_lock};
        for (auto it = failed.rbegin(); it != failed.rend(); ++it)
            queue.push_front(std::move(*it));
    }
    co_return acked;
}
} // namespace detail

} // namespace cnetboot::framework::mq
