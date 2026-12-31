#include <cnetmod/config.hpp>

import std;
import cnetmod.core.net_init;
import cnetmod.coro;
import cnetmod.io;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.mq.message_queue;

namespace {

namespace cfg = cnetboot::framework::config;
namespace mq = cnetboot::framework::mq;

constexpr int k_skipped = 77;

auto env_or(const char* name, std::string fallback) -> std::string
{
    const char* v = std::getenv(name);
    return (v != nullptr && *v != '\0') ? std::string{v} : std::move(fallback);
}

auto run_broker_roundtrip(
    cnetmod::io_context& io,
    const std::string& backend,
    const std::string& broker_url,
    bool subscribe_first) -> cnetmod::task<std::expected<void, std::string>>
{
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto topic_name = env_or("CNETBOOT_TEST_MQ_TOPIC", "events");
    const auto prefix_override = env_or("CNETBOOT_TEST_MQ_PREFIX", "");
    const auto prefix = prefix_override.empty() ? ("cnetboot-live-" + suffix) : prefix_override;
    auto queue = mq::make_message_queue(
        cfg::mq_options{
            .backend = backend,
            .topic_prefix = prefix,
            .consumer_group = "cnetboot-group-" + suffix,
            .consumer_name = "node-" + suffix,
            .broker_url = broker_url,
            .username = env_or("CNETBOOT_TEST_MQ_USER", ""),
            .password = env_or("CNETBOOT_TEST_MQ_PASS", ""),
        },
        nullptr,
        &io);
    if (!queue)
        co_return std::unexpected{queue.error()};

    std::vector<mq::mq_message> received;
    bool retry = backend == "mqtt" || backend == "kafka";
    auto handler = [&received, &retry](
                       const mq::mq_message& m) -> cnetmod::task<std::expected<void, std::string>> {
        if (std::exchange(retry, false))
            co_return std::unexpected{"retry first delivery"};
        received.push_back(m);
        co_return {};
    };

    // For pub/sub brokers (MQTT) or push-consumer brokers (AMQP), subscribe first.
    if (subscribe_first)
    {
        const auto sub = co_await (*queue)->consume_batch(topic_name, 10, handler);
        if (!sub)
            co_return std::unexpected{std::format("subscribe failed: {}", sub.error())};
    }

    const auto pub = co_await (*queue)->publish({
        .topic = topic_name,
        .tenant_id = "acme",
        .event_type = "billing.invoice.paid",
        .payload_json = "{\"amount\":9900,\"seq\":1,\"backend\":\"" + backend + "\"}",
    });
    if (!pub)
        co_return std::unexpected{std::format("publish failed: {}", pub.error())};

    const bool ordered = backend == "kafka" && !env_or("CNETBOOT_TEST_KAFKA_SECOND_TOPIC", "").empty();
    if (ordered)
    {
        auto second = co_await (*queue)->publish(
            {.topic = topic_name, .tenant_id = "acme", .event_type = "second", .payload_json = "{}"});
        if (!second)
            co_return std::unexpected{second.error()};
    }
    const bool fail_commit = backend == "kafka" && env_or("CNETBOOT_TEST_KAFKA_FAIL_COMMIT", "") == "1";

    // Poll briefly until the broker delivers the message (up to 5s).
    for (int i = 0; i < 50 && received.empty(); ++i)
    {
        const auto got = co_await (*queue)->consume_batch(topic_name, 10, handler);
        if (!got)
        {
            if (fail_commit && received.size() == 1 && got.error().starts_with("Kafka commit failed"))
                co_return {};
            co_return std::unexpected{std::format("consume failed: {}", got.error())};
        }
        if (fail_commit && !received.empty())
            co_return std::unexpected{"injected Kafka commit failure was counted as success"};
        if (!received.empty())
            break;
        co_await cnetmod::async_sleep(io, std::chrono::milliseconds{100});
    }

    if (received.empty())
        co_return std::unexpected{"timed out waiting for broker delivery"};
    if (received[0].tenant_id != "acme" || received[0].event_type != "billing.invoice.paid" ||
        !received[0].payload_json.contains("\"amount\":9900"))
    {
        co_return std::unexpected{std::format(
            "unexpected payload: tenant={} event={} payload={}",
            received[0].tenant_id,
            received[0].event_type,
            received[0].payload_json)};
    }

    if (ordered)
    {
        if (received.size() == 1)
        {
            auto next = co_await (*queue)->consume_batch(topic_name, 1, handler);
            if (!next)
                co_return std::unexpected{next.error()};
        }
        if (received.size() != 2 || received.back().event_type != "second")
            co_return std::unexpected{"failed Kafka delivery did not preserve order"};
        auto other = env_or("CNETBOOT_TEST_KAFKA_SECOND_TOPIC", "");
        auto published = co_await (*queue)->publish(
            {.topic = other, .tenant_id = "acme", .event_type = "switched", .payload_json = "{}"});
        if (!published)
            co_return std::unexpected{published.error()};
        for (int i = 0; i < 20 && received.size() == 2; ++i)
        {
            auto switched = co_await (*queue)->consume_batch(other, 1, handler);
            if (!switched)
                co_return std::unexpected{"Kafka switch: " + switched.error()};
            if (*switched == 0)
                co_await cnetmod::async_sleep(io, std::chrono::milliseconds{100});
        }
        if (received.size() != 3 || received.back().event_type != "switched" ||
            received.back().topic != other)
            co_return std::unexpected{std::format(
                "Kafka switch: {} messages, last event {} on {}",
                received.size(),
                received.back().event_type,
                received.back().topic)};
    }

    // Optional live network-jitter / broker-restart chaos test:
    // disrupt the broker mid-session, then publish & consume a 2nd message on the SAME queue!
    const auto jitter_cmd = env_or("CNETBOOT_TEST_JITTER_CMD", "");
    if (!jitter_cmd.empty())
    {
        std::println("  [jitter] injecting broker disruption: {}", jitter_cmd);
        const int rc = std::system(jitter_cmd.c_str());
        if (rc != 0)
            co_return std::unexpected{std::format("jitter command failed with rc={}", rc)};
        // Let the io_context process the TCP FIN/RST generated while std::system blocked.
        co_await cnetmod::async_sleep(io, std::chrono::milliseconds{150});

        received.clear();
        if (subscribe_first)
        {
            const auto resub = co_await (*queue)->consume_batch(topic_name, 10, handler);
            if (!resub)
                co_return std::unexpected{std::format("post-jitter subscribe failed: {}", resub.error())};
        }
        const auto pub2 = co_await (*queue)->publish({
            .topic = topic_name,
            .tenant_id = "acme",
            .event_type = "billing.invoice.paid",
            .payload_json = "{\"amount\":19900,\"seq\":2,\"after_jitter\":true}",
        });
        if (!pub2)
            co_return std::unexpected{std::format("post-jitter publish failed: {}", pub2.error())};

        for (int i = 0; i < 60 && received.empty(); ++i)
        {
            const auto got = co_await (*queue)->consume_batch(topic_name, 10, handler);
            if (!got)
                co_return std::unexpected{std::format("post-jitter consume failed: {}", got.error())};
            if (!received.empty())
                break;
            co_await cnetmod::async_sleep(io, std::chrono::milliseconds{100});
        }
        if (received.empty() || !received[0].payload_json.contains("\"after_jitter\":true"))
            co_return std::unexpected{"post-jitter message was not delivered after reconnect"};
        std::println("  [jitter] auto-reconnect & post-disruption delivery verified!");
    }
    co_return {};
}

auto run_in_io(cnetmod::io_context& io, std::function<cnetmod::task<void>()> fn) -> void
{
    cnetmod::spawn(
        io,
        [](cnetmod::io_context* ctx, std::function<cnetmod::task<void>()> task_fn) -> cnetmod::task<void> {
            co_await task_fn();
            ctx->stop();
        }(&io, std::move(fn)));
    io.run();
}

} // namespace

auto main() -> int
{
    const auto amqp_url = env_or("CNETBOOT_TEST_AMQP_URL", "");
    const auto amqp10_url = env_or("CNETBOOT_TEST_AMQP10_URL", "");
    const auto mqtt_url = env_or("CNETBOOT_TEST_MQTT_URL", "");
    const auto kafka_url = env_or("CNETBOOT_TEST_KAFKA_URL", "");

    if (amqp_url.empty() && amqp10_url.empty() && mqtt_url.empty() && kafka_url.empty())
    {
        std::println("mq_brokers: no broker env vars set -> skipped");
        return k_skipped;
    }

    cnetmod::net_init network;
    int checks = 0;
    int failures = 0;

    auto test_one = [&](const std::string& name, const std::string& url, bool sub_first) {
        if (url.empty())
            return;
        ++checks;
        auto io = cnetmod::make_io_context();
        if (!io)
        {
            ++failures;
            std::println("FAIL [{}]: could not create io_context", name);
            return;
        }
        std::expected<void, std::string> result;
        run_in_io(*io, [&]() -> cnetmod::task<void> {
            result = co_await run_broker_roundtrip(*io, name, url, sub_first);
        });
        if (result)
        {
            std::println("PASS [{}]: delivery and confirmation checks", name);
        }
        else
        {
            ++failures;
            std::println("FAIL [{}]: {}", name, result.error());
        }
    };

    test_one("amqp", amqp_url, true);
    test_one("amqp10", amqp10_url, false);
    test_one("mqtt", mqtt_url, true);
    test_one("kafka", kafka_url, false);

    std::println("mq_brokers: {} checks, {} failures", checks, failures);
    return failures == 0 ? 0 : 1;
}
