
module cnetboot.tenant.service.api_key_webhook;

import std;
import cnetmod.security.jwt;
import cnetmod.coro.task;
import cnetboot.framework.crypto;
import cnetboot.framework.encoding;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::constant_time_equal;
using cnetboot::framework::to_hex;
using cnetboot::framework::crypto::hmac_sha256_hex;
using cnetboot::framework::crypto::sha256_bytes;

[[nodiscard]] auto system_now_ms() noexcept -> std::int64_t
{
    return cnetboot::framework::now_ms();
}

[[nodiscard]] auto random_hex(std::size_t bytes) -> std::string
{
    std::random_device rd;
    std::vector<std::uint8_t> buf(bytes);
    for (auto& b : buf)
        b = static_cast<std::uint8_t>(rd() & 0xFFu);
    return to_hex(buf);
}

} // namespace

auto api_key_record::has_scope(std::string_view scope) const noexcept -> bool
{
    return scopes.contains("*") || scopes.contains(scope);
}

auto api_key_store::prepare_issue(const tenant_scope& scope, std::string name,
    std::vector<std::string> scopes, std::int64_t ttl_ms) -> issued_api_key
{
    const auto now = system_now_ms();
    const auto prefix = std::format("cnb_live_{}", random_hex(4));
    const auto secret = random_hex(24);
    const auto plaintext = std::format("{}_{}", prefix, secret);
    const auto hash = to_hex(sha256_bytes(plaintext));

    api_key_record record{
        .key_id = "key-" + cnetmod::security::generate_secure_token(16),
        .tenant_id = std::string{scope.tenant_id()},
        .name = std::move(name),
        .prefix = prefix,
        .key_hash = hash,
        .created_at_ms = now,
        .expires_at_ms = ttl_ms > 0 ? now + ttl_ms : 0,
    };
    for (auto& item : scopes)
        record.scopes.insert(std::move(item));

    return issued_api_key{.record = std::move(record), .plaintext = plaintext};
}

auto api_key_store::issue(const tenant_scope& scope, std::string name,
    std::vector<std::string> scopes, std::int64_t ttl_ms) -> issued_api_key
{
    auto issued = prepare_issue(scope, std::move(name), std::move(scopes), ttl_ms);
    hydrate(issued.record);
    return issued;
}

auto api_key_store::authenticate(std::string_view raw_key, std::int64_t now_ms) const
    -> std::expected<api_key_record, error_code>
{
    if (raw_key.empty())
        return std::unexpected{error_code::auth_token_missing};
    const auto hash = to_hex(sha256_bytes(raw_key));
    const auto effective_now = now_ms > 0 ? now_ms : system_now_ms();

    std::shared_lock lock{mutex_};
    const auto id_it = hash_to_id_.find(hash);
    if (id_it == hash_to_id_.end())
        return std::unexpected{error_code::auth_token_invalid};
    const auto rec_it = by_id_.find(id_it->second);
    if (rec_it == by_id_.end())
        return std::unexpected{error_code::auth_token_invalid};

    const auto& rec = rec_it->second;
    if (rec.revoked)
        return std::unexpected{error_code::auth_token_invalid};
    if (rec.expires_at_ms > 0 && effective_now >= rec.expires_at_ms)
        return std::unexpected{error_code::auth_token_expired};
    return rec;
}

auto api_key_store::revoke(const tenant_scope& scope, std::string_view key_id) -> bool
{
    std::unique_lock lock{mutex_};
    const auto it = by_id_.find(key_id);
    if (it == by_id_.end())
        return false;
    if (!scope.is_system_admin() && it->second.tenant_id != scope.tenant_id())
        return false;
    it->second.revoked = true;
    return true;
}

void api_key_store::hydrate(api_key_record record)
{
    std::unique_lock lock{mutex_};
    hash_to_id_[record.key_hash] = record.key_id;
    by_id_[record.key_id] = std::move(record);
}

auto api_key_store::find_by_id(std::string_view key_id) const
    -> std::optional<api_key_record>
{
    std::shared_lock lock{mutex_};
    const auto it = by_id_.find(key_id);
    if (it == by_id_.end())
        return std::nullopt;
    return it->second;
}

auto sign_webhook_payload(std::string_view secret, std::int64_t timestamp_sec,
    std::string_view payload) -> std::string
{
    const auto signed_content = std::format("{}.{}", timestamp_sec, payload);
    return std::format("v1={}", hmac_sha256_hex(secret, signed_content));
}

auto verify_webhook_signature(std::string_view secret, std::int64_t timestamp_sec,
    std::string_view payload, std::string_view signature) noexcept -> bool
{
    const auto expected = sign_webhook_payload(secret, timestamp_sec, payload);
    return constant_time_equal(expected, signature);
}

webhook_dispatcher::webhook_dispatcher(webhook_transport transport) noexcept
    : transport_{std::move(transport)}
{
}

void webhook_dispatcher::register_subscription(const tenant_scope& scope,
    webhook_subscription subscription)
{
    subscription.tenant_id = std::string{scope.tenant_id()};
    hydrate(std::move(subscription));
}

void webhook_dispatcher::hydrate(webhook_subscription subscription)
{
    std::unique_lock lock{mutex_};
    for (auto& existing : subscriptions_)
    {
        if (!subscription.subscription_id.empty() &&
            existing.tenant_id == subscription.tenant_id &&
            existing.subscription_id == subscription.subscription_id)
        {
            existing = std::move(subscription);
            return;
        }
    }
    subscriptions_.push_back(std::move(subscription));
}

void webhook_dispatcher::update_subscription(webhook_subscription settings)
{
    std::unique_lock lock{mutex_};
    for (auto& sub : subscriptions_)
    {
        if (sub.tenant_id != settings.tenant_id || sub.subscription_id != settings.subscription_id)
            continue;
        sub.endpoint_url = std::move(settings.endpoint_url);
        sub.events = std::move(settings.events);
        sub.enabled = settings.enabled;
        return;
    }
}

void webhook_dispatcher::remove_subscription(std::string_view tenant_id, std::string_view id)
{
    std::unique_lock lock{mutex_};
    std::erase_if(subscriptions_, [&](const auto& sub) {
        return sub.tenant_id == tenant_id && sub.subscription_id == id;
    });
}

auto webhook_dispatcher::dispatch(const tenant_scope& scope,
    std::string_view event_type, std::string payload) -> cnetmod::task<std::size_t>
{
    auto result = co_await dispatch_report(scope, event_type, std::move(payload));
    co_return result.delivered;
}

auto webhook_dispatcher::dispatch_report(const tenant_scope& scope,
    std::string_view event_type, std::string payload, std::int64_t outbox_id) -> cnetmod::task<webhook_dispatch_result>
{
    std::vector<webhook_subscription> matched;
    {
        std::shared_lock lock{mutex_};
        for (const auto& sub : subscriptions_)
        {
            if (sub.enabled && sub.tenant_id == scope.tenant_id() &&
                (sub.events.contains("*") || sub.events.contains(event_type)))
                matched.push_back(sub);
        }
    }

    const auto ts = system_now_ms() / 1000;
    std::size_t delivered = 0;
    for (const auto& sub : matched)
    {
        webhook_delivery delivery{
            .delivery_id = outbox_id > 0
                ? std::format("wh-{}-{}", outbox_id, cnetboot::framework::crypto::sha256_hex(sub.subscription_id))
                : std::format("wh-{}-{}", scope.tenant_id(),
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

auto make_webhook_reactor(webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules, std::string topic_pattern) -> event_reactor
{
    return event_reactor{
        .name = "signed_webhooks",
        .topic_pattern = std::move(topic_pattern),
        .handler = [&dispatcher, &capsules](
            const cnetboot::framework::saas::tenant_event& event) -> cnetmod::task<bool>
        {
            const auto scope = cnetboot::framework::saas::tenant_scope_issuer::issue_from_store(
                capsules, event.tenant_id);
            if (!scope)
                co_return false;
            const auto result = co_await dispatcher.dispatch_report(
                *scope, event.event_type, event.payload_json);
            co_return result.complete();
        },
    };
}

} // namespace cnetboot::tenant
