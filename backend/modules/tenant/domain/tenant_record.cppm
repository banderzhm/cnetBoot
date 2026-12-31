module;

#include <cnetmod/orm.hpp>

/**
 * @brief ORM entity definitions for V008 tenant control-plane tables.
 */
export module cnetboot.tenant.domain.tenant_record;

import std;
import cnetmod.orm;

export namespace cnetboot::tenant {

struct saas_api_key_record
{
    std::string key_id;
    std::string tenant_id;
    std::string name;
    std::string prefix;
    std::string key_hash;
    std::string scopes_json{"[\"*\"]"};
    std::int64_t expires_at_ms{0};
    int revoked{0};
    std::int64_t created_at_ms{0};
};

struct saas_webhook_record
{
    std::string subscription_id;
    std::string tenant_id;
    std::string endpoint_url;
    std::string encrypted_secret;
    std::string events_json{"[\"*\"]"};
    int enabled{1};
    std::int64_t created_at{0};
};

struct saas_workspace_invite_record
{
    std::string token;
    std::string tenant_id;
    std::string email;
    std::string role{"member"};
    std::uint64_t dept_id{0};
    std::int64_t expires_at_ms{0};
    int accepted{0};
    std::int64_t created_at{0};
};

} // namespace cnetboot::tenant

CNETMOD_MODEL(
    cnetboot::tenant::saas_api_key_record,
    "saas_api_key",
    CNETMOD_FIELD(key_id, "key_id", varchar, PK),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar, TENANT_ID),
    CNETMOD_FIELD(name, "name", varchar),
    CNETMOD_FIELD(prefix, "prefix", varchar),
    CNETMOD_FIELD(key_hash, "key_hash", varchar),
    CNETMOD_FIELD(scopes_json, "scopes_json", text),
    CNETMOD_FIELD(expires_at_ms, "expires_at_ms", bigint),
    CNETMOD_FIELD(revoked, "revoked", int_),
    CNETMOD_FIELD(created_at_ms, "created_at_ms", bigint))

CNETMOD_MODEL(
    cnetboot::tenant::saas_webhook_record,
    "saas_webhook_subscription",
    CNETMOD_FIELD(subscription_id, "subscription_id", varchar, PK),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar, TENANT_ID),
    CNETMOD_FIELD(endpoint_url, "endpoint_url", varchar),
    CNETMOD_FIELD(encrypted_secret, "encrypted_secret", text),
    CNETMOD_FIELD(events_json, "events_json", text),
    CNETMOD_FIELD(enabled, "enabled", int_),
    CNETMOD_FIELD(created_at, "created_at", bigint))

CNETMOD_MODEL(
    cnetboot::tenant::saas_workspace_invite_record,
    "saas_workspace_invite",
    CNETMOD_FIELD(token, "token", varchar, PK),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar, TENANT_ID),
    CNETMOD_FIELD(email, "email", varchar),
    CNETMOD_FIELD(role, "role", varchar),
    CNETMOD_FIELD(dept_id, "dept_id", bigint),
    CNETMOD_FIELD(expires_at_ms, "expires_at_ms", bigint),
    CNETMOD_FIELD(accepted, "accepted", int_),
    CNETMOD_FIELD(created_at, "created_at", bigint))
