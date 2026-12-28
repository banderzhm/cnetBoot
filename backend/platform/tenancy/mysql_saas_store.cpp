
module cnetboot.framework.saas.mysql_store;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.orm;
import cnetmod.protocol.mysql;
import cnetboot.framework.db.transient_retry;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.records;

namespace cnetboot::framework::saas {
namespace {

using cnetboot::framework::now_ms;

[[nodiscard]] auto parse_string_array(std::string_view raw) -> std::vector<std::string>
{
    std::vector<std::string> out;
    if (raw.empty())
        return out;
    const auto doc = cnetmod::json::parse_document(raw);
    if (!doc || !doc->is_array())
        return out;
    for (const auto& item : doc->get_array())
        if (item.is_string())
            out.push_back(item.get<std::string>());
    return out;
}

[[nodiscard]] auto write_string_array(const std::vector<std::string>& items) -> std::string
{
    auto arr = cnetmod::json::array();
    for (const auto& item : items)
        arr.get_array().emplace_back(item);
    return cnetmod::json::write_document(arr).value_or("[]");
}

[[nodiscard]] auto write_string_set(const std::set<std::string, std::less<>>& items) -> std::string
{
    auto arr = cnetmod::json::array();
    for (const auto& item : items)
        arr.get_array().emplace_back(item);
    return cnetmod::json::write_document(arr).value_or("[]");
}

} // namespace

mysql_tenant_capsule_sync::mysql_tenant_capsule_sync(
    cnetmod::application::managed_repository<tenant_capsule_record> capsules,
    tenant_capsule_store& store) noexcept
    : capsules_{std::move(capsules)},
      store_{&store}
{
}

auto mysql_tenant_capsule_sync::sync_once()
    -> cnetmod::task<std::expected<std::size_t, std::string>>
{
    co_return co_await cnetboot::framework::db::retry_idempotent_db(
        [this]() -> cnetmod::task<std::expected<std::size_t, std::string>>
        {
            cnetmod::orm::query_wrapper<tenant_capsule_record> query;
            query.eq(&tenant_capsule_record::status, std::string{"active"});
            const auto rows = co_await capsules_.list(query);
            if (!rows.ok())
                co_return std::unexpected{rows.error_msg};

            std::vector<tenant_capsule> batch;
            batch.reserve(rows.data.size());
            for (const auto& row : rows.data)
            {
                tenant_capsule cap{
                    .tenant_id = row.tenant_id,
                    .plan = row.plan,
                    .version = static_cast<std::uint64_t>(row.version),
                    .allowed_models = parse_string_array(row.allowed_models_json),
                    .allow_thinking = row.allow_thinking != 0,
                    .allow_fast_mode = row.allow_fast_mode != 0,
                    .max_thinking_budget = row.max_thinking_budget,
                    .max_concurrent_streams = static_cast<std::uint32_t>(row.max_concurrent_streams),
                    .gas_exempt = row.gas_exempt != 0,
                    .byok_provider = row.byok_provider,
                };
                for (auto& feat : parse_string_array(row.features_json))
                    cap.features.insert(std::move(feat));
                batch.push_back(std::move(cap));
            }
            store_->replace_all(std::move(batch));
            co_return rows.data.size();
        });
}

auto mysql_tenant_capsule_sync::save_on(
    cnetmod::mysql::client& conn, const tenant_capsule& cap)
    -> cnetmod::task<std::expected<void, std::string>>
{
    using pv = cnetmod::mysql::param_value;
    const auto now = now_ms();
    const auto allowed_models_json = write_string_array(cap.allowed_models);
    const auto features_json = write_string_set(cap.features);
    const auto res = co_await conn.execute(cnetmod::mysql::with_params(
        "INSERT INTO saas_tenant_capsule "
        "(tenant_id, plan, version, allowed_models_json, allow_thinking, allow_fast_mode, "
        "max_thinking_budget, max_concurrent_streams, gas_exempt, byok_provider, "
        "features_json, status, created_at, updated_at) "
        "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, 'active', {}, {}) "
        "ON DUPLICATE KEY UPDATE "
        "plan=VALUES(plan), version=VALUES(version), "
        "allowed_models_json=VALUES(allowed_models_json), "
        "allow_thinking=VALUES(allow_thinking), allow_fast_mode=VALUES(allow_fast_mode), "
        "max_thinking_budget=VALUES(max_thinking_budget), "
        "max_concurrent_streams=VALUES(max_concurrent_streams), "
        "gas_exempt=VALUES(gas_exempt), byok_provider=VALUES(byok_provider), "
        "features_json=VALUES(features_json), status='active', "
        "updated_at=VALUES(updated_at)",
        {pv::from_string(cap.tenant_id),
         pv::from_string(cap.plan),
         pv::from_int(static_cast<std::int64_t>(cap.version)),
         pv::from_string(allowed_models_json),
         pv::from_int(cap.allow_thinking ? 1 : 0),
         pv::from_int(cap.allow_fast_mode ? 1 : 0),
         pv::from_int(cap.max_thinking_budget),
         pv::from_int(static_cast<std::int64_t>(cap.max_concurrent_streams)),
         pv::from_int(cap.gas_exempt ? 1 : 0),
         pv::from_string(cap.byok_provider),
         pv::from_string(features_json),
         pv::from_int(now),
         pv::from_int(now)}));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto mysql_tenant_capsule_sync::save(const tenant_capsule& cap)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms();
    tenant_capsule_record row{
        .tenant_id = cap.tenant_id,
        .plan = cap.plan,
        .version = static_cast<std::int64_t>(cap.version),
        .allowed_models_json = write_string_array(cap.allowed_models),
        .allow_thinking = cap.allow_thinking ? 1 : 0,
        .allow_fast_mode = cap.allow_fast_mode ? 1 : 0,
        .max_thinking_budget = cap.max_thinking_budget,
        .max_concurrent_streams = static_cast<std::int64_t>(cap.max_concurrent_streams),
        .gas_exempt = cap.gas_exempt ? 1 : 0,
        .byok_provider = cap.byok_provider,
        .features_json = write_string_set(cap.features),
        .status = "active",
        .created_at = now,
        .updated_at = now,
    };

    const auto res = co_await capsules_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

mysql_gas_ledger_writer::mysql_gas_ledger_writer(
    cnetmod::application::managed_repository<gas_ledger_record> ledger) noexcept
    : ledger_{std::move(ledger)}
{
}

auto mysql_gas_ledger_writer::append(const ledger_entry& entry)
    -> cnetmod::task<std::expected<void, std::string>>
{
    gas_ledger_record row{
        .reservation_id = entry.reservation_id,
        .tenant_id = entry.tenant_id,
        .debit_account = entry.debit_account,
        .credit_account = entry.credit_account,
        .amount = entry.amount,
        .reference = entry.reference,
        .settled_at_ms = entry.settled_at_ms,
    };
    const auto saved = co_await ledger_.save(row);
    if (!saved.ok())
        co_return std::unexpected{saved.error_msg};
    co_return {};
}

} // namespace cnetboot::framework::saas
