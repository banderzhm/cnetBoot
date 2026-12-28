module;

#include <cnetmod/orm.hpp>

export module cnetboot.framework.saas.records;

import std;
import cnetmod.orm;

export namespace cnetboot::framework::saas {

struct tenant_capsule_record
{
    std::string tenant_id;
    std::string plan{"free"};
    std::int64_t version{1};
    std::string allowed_models_json{"[]"};
    int allow_thinking{1};
    int allow_fast_mode{0};
    int max_thinking_budget{0};
    std::int64_t max_concurrent_streams{4};
    int gas_exempt{0};
    std::string byok_provider;
    std::string features_json{"[]"};
    std::string status{"active"};
    std::int64_t created_at{};
    std::int64_t updated_at{};
};

struct gas_ledger_record
{
    std::uint64_t id{};
    std::string reservation_id;
    std::string tenant_id;
    std::string debit_account;
    std::string credit_account;
    std::int64_t amount{};
    std::string reference;
    std::int64_t settled_at_ms{};
};

} // namespace cnetboot::framework::saas

CNETMOD_MODEL(cnetboot::framework::saas::tenant_capsule_record, "saas_tenant_capsule",
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar, PK),
    CNETMOD_FIELD(plan, "plan", varchar),
    CNETMOD_FIELD(version, "version", bigint),
    CNETMOD_FIELD(allowed_models_json, "allowed_models_json", text),
    CNETMOD_FIELD(allow_thinking, "allow_thinking", int_),
    CNETMOD_FIELD(allow_fast_mode, "allow_fast_mode", int_),
    CNETMOD_FIELD(max_thinking_budget, "max_thinking_budget", int_),
    CNETMOD_FIELD(max_concurrent_streams, "max_concurrent_streams", bigint),
    CNETMOD_FIELD(gas_exempt, "gas_exempt", int_),
    CNETMOD_FIELD(byok_provider, "byok_provider", varchar),
    CNETMOD_FIELD(features_json, "features_json", text),
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(created_at, "created_at", bigint),
    CNETMOD_FIELD(updated_at, "updated_at", bigint))

CNETMOD_MODEL(cnetboot::framework::saas::gas_ledger_record, "saas_gas_ledger",
    CNETMOD_FIELD(id, "id", bigint, PK | AUTO_INC),
    CNETMOD_FIELD(reservation_id, "reservation_id", varchar),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(debit_account, "debit_account", varchar),
    CNETMOD_FIELD(credit_account, "credit_account", varchar),
    CNETMOD_FIELD(amount, "amount", bigint),
    CNETMOD_FIELD(reference, "reference", varchar),
    CNETMOD_FIELD(settled_at_ms, "settled_at_ms", bigint))
