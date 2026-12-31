export module cnetboot.tenant.service.api_key_service;

import std;
import cnetmod.coro.shared_mutex;
import cnetboot.framework.security.current_user;
import cnetmod.json;
import cnetboot.tenant.mapper.api_key_mapper;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.dto.api_key_dto;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::tenant {

using cnetboot::framework::saas::tenant_scope;

struct api_key_record
{
    std::string key_id;
    std::string tenant_id;
    std::string name;
    std::string prefix;
    std::string key_hash;
    std::set<std::string, std::less<>> scopes;
    std::int64_t created_at_ms{};
    std::int64_t expires_at_ms{0}; ///< 0 means no expiration.
    bool revoked{false};

    [[nodiscard]] auto has_scope(std::string_view scope) const noexcept -> bool;
};

struct issued_api_key
{
    api_key_record record;
    std::string plaintext; ///< Returned once on creation; never stored.
};

class api_key_store
{
public:
    [[nodiscard]] static auto prepare_issue(
        const tenant_scope& scope,
        std::string name,
        std::vector<std::string> scopes,
        std::int64_t ttl_ms = 0) -> issued_api_key;

    [[nodiscard]] auto issue(
        const tenant_scope& scope,
        std::string name,
        std::vector<std::string> scopes,
        std::int64_t ttl_ms = 0) -> cnetmod::task<issued_api_key>;

    [[nodiscard]] auto authenticate(std::string_view raw_key, std::int64_t now_ms = 0) const
        -> cnetmod::task<std::expected<api_key_record, cnetboot::framework::error::error_code>>;

    auto revoke(const tenant_scope& scope, std::string_view key_id) -> cnetmod::task<bool>;

    auto hydrate(api_key_record record) -> cnetmod::task<void>;

    [[nodiscard]] auto find_by_id(std::string_view key_id) const
        -> cnetmod::task<std::optional<api_key_record>>;

private:
    mutable cnetmod::async_shared_mutex state_guard_;
    std::map<std::string, api_key_record, std::less<>> by_id_;
    std::map<std::string, std::string, std::less<>> hash_to_id_;
};

struct api_key_identity
{
    std::string tenant_id;
    security::current_user principal;
};

// Publish only confirmed writes. A missing writer denotes the in-memory profile.
class api_key_service
{
    using error = framework::error::error_code;
    std::shared_ptr<api_key_mapper> writer_;

    std::shared_ptr<api_key_store> keys_;

    auto persist(const api_key_record& rec) const -> cnetmod::task<bool>
    {
        if (!writer_)
            co_return true;
        auto scopes = cnetmod::json::write(std::vector<std::string>{rec.scopes.begin(), rec.scopes.end()});
        if (!scopes)
            co_return false;
        const saas_api_key_record row{
            .key_id = rec.key_id,
            .tenant_id = rec.tenant_id,
            .name = rec.name,
            .prefix = rec.prefix,
            .key_hash = rec.key_hash,
            .scopes_json = std::move(*scopes),
            .expires_at_ms = rec.expires_at_ms,
            .revoked = rec.revoked ? 1 : 0,
            .created_at_ms = rec.created_at_ms
        };
        co_return (co_await writer_->save_api_key(row)).has_value();
    }

public:
    explicit api_key_service(
        std::shared_ptr<api_key_store> keys,
        std::shared_ptr<api_key_mapper> writer = {})
        : writer_{std::move(writer)},
          keys_{std::move(keys)}
    {
        if (!keys_)
            throw std::invalid_argument{"api_key store required"};
    }

    [[nodiscard]] auto authenticate(std::string_view key) const
        -> cnetmod::task<std::expected<api_key_identity, error>>
    {
        auto record = co_await keys_->authenticate(key);
        if (!record)
            co_return std::unexpected{record.error()};
        co_return api_key_identity{
            .tenant_id = std::move(record->tenant_id),
            .principal = {
                .username = std::format("apikey:{}", record->name),
                .roles = {"api_key"},
                .permissions = std::vector<std::string>{record->scopes.begin(), record->scopes.end()},
            },
        };
    }

    auto create(const framework::saas::tenant_scope& scope, const dto::create_api_key_request& body) const
        -> cnetmod::task<std::expected<dto::create_api_key_response, error>>
    {
        if (!body.name)
            co_return std::unexpected{error::request_invalid_argument};
        auto issued = co_await issue(
            api_key_store::prepare_issue(
                scope,
                *body.name,
                body.scopes.value_or(std::vector<std::string>{"*"}),
                body.ttlMs.value_or(0)));
        if (!issued)
            co_return std::unexpected{issued.error()};
        co_return dto::create_api_key_response{
            .keyId = issued->record.key_id,
            .prefix = issued->record.prefix,
            .plaintext = issued->plaintext,
            .expiresAtMs = issued->record.expires_at_ms,
        };
    }

    auto revoke_key(const framework::saas::tenant_scope& scope, std::string_view id) const
        -> cnetmod::task<std::expected<dto::revoke_api_key_response, error>>
    {
        auto result = co_await revoke(scope, id);
        if (!result)
            co_return std::unexpected{result.error()};
        co_return dto::revoke_api_key_response{.revoked = true};
    }

    auto issue(issued_api_key candidate) const -> cnetmod::task<std::expected<issued_api_key, error>>
    {
        if (!(co_await persist(candidate.record)))
            co_return std::unexpected{error::system_internal_error};
        co_await keys_->hydrate(candidate.record);
        co_return candidate;
    }

    auto revoke(const framework::saas::tenant_scope& scope, std::string_view id) const
        -> cnetmod::task<std::expected<void, error>>
    {
        auto rec = co_await keys_->find_by_id(id);
        if (!rec || (!scope.is_system_admin() && rec->tenant_id != scope.tenant_id()))
            co_return std::unexpected{error::request_not_found};
        rec->revoked = true;
        if (!(co_await persist(*rec)))
            co_return std::unexpected{error::system_internal_error};
        co_await keys_->hydrate(std::move(*rec));
        co_return std::expected<void, error>{};
    }
};

} // namespace cnetboot::tenant
