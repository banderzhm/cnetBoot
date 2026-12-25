
module cnetboot.tenant.service.api_key_webhook;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;

[[nodiscard]] auto system_now_ms() noexcept -> std::int64_t
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// Compact RFC 6234 SHA-256 + RFC 2104 HMAC-SHA256 (zero external dependencies).
[[nodiscard]] auto sha256_bytes(std::string_view input) -> std::array<std::uint8_t, 32>
{
    static constexpr std::array<std::uint32_t, 64> k{
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };

    std::array<std::uint32_t, 8> h{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };

    const std::uint64_t bit_len = static_cast<std::uint64_t>(input.size()) * 8u;
    std::vector<std::uint8_t> msg(input.size());
    for (std::size_t i = 0; i < input.size(); ++i)
        msg[i] = static_cast<std::uint8_t>(input[i]);
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u)
        msg.push_back(0u);
    for (int shift = 56; shift >= 0; shift -= 8)
        msg.push_back(static_cast<std::uint8_t>((bit_len >> shift) & 0xFFu));

    auto rotr = [](std::uint32_t x, unsigned n) noexcept -> std::uint32_t
    {
        return (x >> n) | (x << (32u - n));
    };

    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64u)
    {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16u; ++i)
        {
            const std::size_t j = chunk + i * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[j]) << 24u) |
                (static_cast<std::uint32_t>(msg[j + 1]) << 16u) |
                (static_cast<std::uint32_t>(msg[j + 2]) << 8u) |
                static_cast<std::uint32_t>(msg[j + 3]);
        }
        for (std::size_t i = 16u; i < 64u; ++i)
        {
            const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        auto [a, b, c, d, e, f, g, hh] = h;
        for (std::size_t i = 0; i < 64u; ++i)
        {
            const auto s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const auto ch = (e & f) ^ ((~e) & g);
            const auto temp1 = hh + s1 + ch + k[i] + w[i];
            const auto s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const auto maj = (a & b) ^ (a & c) ^ (b & c);
            const auto temp2 = s0 + maj;

            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < 8u; ++i)
    {
        digest[i * 4 + 0] = static_cast<std::uint8_t>((h[i] >> 24u) & 0xFFu);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((h[i] >> 16u) & 0xFFu);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((h[i] >> 8u) & 0xFFu);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(h[i] & 0xFFu);
    }
    return digest;
}

[[nodiscard]] auto to_hex(std::span<const std::uint8_t> bytes) -> std::string
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto b : bytes)
    {
        out.push_back(digits[b >> 4u]);
        out.push_back(digits[b & 0x0Fu]);
    }
    return out;
}

[[nodiscard]] auto hmac_sha256_hex(std::string_view key, std::string_view data) -> std::string
{
    std::array<std::uint8_t, 64> block{};
    if (key.size() > 64u)
    {
        const auto hashed = sha256_bytes(key);
        std::ranges::copy(hashed, block.begin());
    }
    else
    {
        for (std::size_t i = 0; i < key.size(); ++i)
            block[i] = static_cast<std::uint8_t>(key[i]);
    }

    std::string inner;
    inner.reserve(64u + data.size());
    for (const auto b : block)
        inner.push_back(static_cast<char>(b ^ 0x36u));
    inner.append(data);
    const auto inner_hash = sha256_bytes(inner);

    std::string outer;
    outer.reserve(64u + 32u);
    for (const auto b : block)
        outer.push_back(static_cast<char>(b ^ 0x5Cu));
    for (const auto b : inner_hash)
        outer.push_back(static_cast<char>(b));
    return to_hex(sha256_bytes(outer));
}

[[nodiscard]] auto constant_time_equal(std::string_view a, std::string_view b) noexcept -> bool
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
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

auto api_key_store::issue(const tenant_scope& scope, std::string name,
    std::vector<std::string> scopes, std::int64_t ttl_ms) -> issued_api_key
{
    const auto now = system_now_ms();
    const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto prefix = std::format("cnb_live_{}", random_hex(4));
    const auto secret = random_hex(24);
    const auto plaintext = std::format("{}_{}", prefix, secret);
    const auto hash = to_hex(sha256_bytes(plaintext));

    api_key_record record{
        .key_id = std::format("key-{}-{}", scope.tenant_id(), seq),
        .tenant_id = std::string{scope.tenant_id()},
        .name = std::move(name),
        .prefix = prefix,
        .key_hash = hash,
        .created_at_ms = now,
        .expires_at_ms = ttl_ms > 0 ? now + ttl_ms : 0,
    };
    for (auto& item : scopes)
        record.scopes.insert(std::move(item));

    {
        std::unique_lock lock{mutex_};
        hash_to_id_[record.key_hash] = record.key_id;
        by_id_[record.key_id] = record;
    }
    return issued_api_key{.record = std::move(record), .plaintext = plaintext};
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
    std::unique_lock lock{mutex_};
    subscriptions_.push_back(std::move(subscription));
}

auto webhook_dispatcher::dispatch(const tenant_scope& scope,
    std::string_view event_type, std::string payload) -> cnetmod::task<std::size_t>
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
            .delivery_id = std::format("wh-{}-{}", scope.tenant_id(),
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
    co_return delivered;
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
                co_return true;
            (void)co_await dispatcher.dispatch(*scope, event.event_type, event.payload_json);
            co_return true;
        },
    };
}

} // namespace cnetboot::tenant
