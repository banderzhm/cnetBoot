
export module cnetboot.framework.saas.mysql_store;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.records;

export namespace cnetboot::framework::saas {


class mysql_tenant_capsule_sync
{
public:
    mysql_tenant_capsule_sync(
        cnetmod::application::managed_repository<tenant_capsule_record> capsules,
        tenant_capsule_store& store) noexcept;

    /// Upsert a tenant capsule on a caller-owned MySQL connection (e.g. inside an active
    /// unit_of_work transaction). Single source of truth for saas_tenant_capsule SQL.
    [[nodiscard]] static auto save_on(
        cnetmod::mysql::client& conn, const tenant_capsule& capsule)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto sync_once()
        -> cnetmod::task<std::expected<std::size_t, std::string>>;

    [[nodiscard]] auto save(const tenant_capsule& capsule)
        -> cnetmod::task<std::expected<void, std::string>>;

private:
    cnetmod::application::managed_repository<tenant_capsule_record> capsules_;
    tenant_capsule_store* store_;
};


class mysql_gas_ledger_writer
{
public:
    explicit mysql_gas_ledger_writer(
        cnetmod::application::managed_repository<gas_ledger_record> ledger) noexcept;

    [[nodiscard]] auto append(const ledger_entry& entry)
        -> cnetmod::task<std::expected<void, std::string>>;

private:
    cnetmod::application::managed_repository<gas_ledger_record> ledger_;
};

} // namespace cnetboot::framework::saas
