module cnetboot.tenant.service.webhook_service;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.crypto;
import cnetboot.framework.encoding;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

namespace cnetboot::tenant {
namespace {

using cnetboot::framework::constant_time_equal;
using cnetboot::framework::crypto::hmac_sha256_hex;

} // namespace

auto sign_webhook_payload(std::string_view secret, std::int64_t timestamp_sec, std::string_view payload)
    -> std::string
{
    const auto signed_content = std::format("{}.{}", timestamp_sec, payload);
    return std::format("v1={}", hmac_sha256_hex(secret, signed_content));
}

auto verify_webhook_signature(
    std::string_view secret,
    std::int64_t timestamp_sec,
    std::string_view payload,
    std::string_view signature) noexcept -> bool
{
    const auto expected = sign_webhook_payload(secret, timestamp_sec, payload);
    return constant_time_equal(expected, signature);
}

webhook_dispatcher::webhook_dispatcher(webhook_transport transport) noexcept
    : transport_{std::move(transport)}
{}

auto webhook_dispatcher::register_subscription(const tenant_scope& scope, webhook_subscription subscription)
    -> cnetmod::task<void>
{
    subscription.tenant_id = std::string{scope.tenant_id()};
    co_await hydrate(std::move(subscription));
}

auto webhook_dispatcher::hydrate(webhook_subscription subscription) -> cnetmod::task<void>
{
    co_await state_guard_.lock();
    cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
    for (auto& existing : subscriptions_)
    {
        if (!subscription.subscription_id.empty() && existing.tenant_id == subscription.tenant_id &&
            existing.subscription_id == subscription.subscription_id)
        {
            existing = std::move(subscription);
            co_return;
        }
    }
    subscriptions_.push_back(std::move(subscription));
}

auto webhook_dispatcher::update_subscription(webhook_subscription settings) -> cnetmod::task<void>
{
    co_await state_guard_.lock();
    cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
    for (auto& sub : subscriptions_)
    {
        if (sub.tenant_id != settings.tenant_id || sub.subscription_id != settings.subscription_id)
            continue;
        sub.endpoint_url = std::move(settings.endpoint_url);
        sub.events = std::move(settings.events);
        sub.enabled = settings.enabled;
        co_return;
    }
}

auto webhook_dispatcher::remove_subscription(std::string_view tenant_id, std::string_view id)
    -> cnetmod::task<void>
{
    co_await state_guard_.lock();
    cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
    std::erase_if(subscriptions_, [&](const auto& sub) {
        return sub.tenant_id == tenant_id && sub.subscription_id == id;
    });
}

auto webhook_dispatcher::dispatch(
    const tenant_scope& scope,
    std::string_view event_type,
    std::string payload) -> cnetmod::task<std::size_t>
{
    auto result = co_await dispatch_report(scope, event_type, std::move(payload));
    co_return result.delivered;
}

auto webhook_dispatcher::dispatch_report(
    const tenant_scope& scope,
    std::string_view event_type,
    std::string payload,
    std::int64_t outbox_id) -> cnetmod::task<webhook_dispatch_result>
{
    std::vector<webhook_subscription> matched;
    {
        co_await state_guard_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_guard_, std::adopt_lock};
        for (const auto& sub : subscriptions_)
        {
            if (sub.enabled && sub.tenant_id == scope.tenant_id() &&
                (sub.events.contains("*") || sub.events.contains(event_type)))
                matched.push_back(sub);
        }
    }

    const auto ts = cnetboot::framework::now_ms() / 1000;
    std::size_t delivered = 0;
    for (const auto& sub : matched)
    {
        webhook_delivery delivery{
            .delivery_id = outbox_id > 0 ? std::format(
                                               "wh-{}-{}",
                                               outbox_id,
                                               cnetboot::framework::crypto::sha256_hex(sub.subscription_id))
                                         : std::format(
                                               "wh-{}-{}",
                                               scope.tenant_id(),
                                               sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
            .subscription_id = sub.subscription_id,
            .tenant_id = sub.tenant_id,
            .endpoint_url = sub.endpoint_url,
            .event_type = std::string{event_type},
            .payload = payload,
            .timestamp_sec = ts,
            .signature = sign_webhook_payload(sub.signing_secret, ts, payload),
        };
        if (transport_ && co_await transport_(delivery))
            ++delivered;
    }
    co_return webhook_dispatch_result{matched.size(), delivered};
}

auto make_webhook_reactor(
    webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules,
    std::string topic_pattern) -> event_reactor
{
    return event_reactor{
        .name = "signed_webhooks",
        .topic_pattern = std::move(topic_pattern),
        .handler = [&dispatcher, &capsules](
                       const cnetboot::framework::saas::tenant_event& event) -> cnetmod::task<bool> {
            const auto scope = cnetboot::framework::saas::tenant_scope_issuer::issue_from_store(
                capsules,
                event.tenant_id);
            if (!scope)
                co_return false;
            const auto result = co_await dispatcher.dispatch_report(
                *scope,
                event.event_type,
                event.payload_json);
            co_return result.complete();
        },
    };
}

} // namespace cnetboot::tenant
