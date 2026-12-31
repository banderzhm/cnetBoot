module cnetboot.tenant.service.api_key_service;

import std;
import cnetmod.security.jwt;
import cnetmod.coro.task;
import cnetboot.framework.crypto;
import cnetboot.framework.encoding;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::to_hex;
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

} // namespace cnetboot::tenant
