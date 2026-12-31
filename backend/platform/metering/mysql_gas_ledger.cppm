module;

#include <cnetmod/orm.hpp>

export module cnetboot.platform.metering.mysql_ledger;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.saas.gas_meter;

export namespace cnetboot::framework::saas {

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

CNETMOD_MODEL(
    cnetboot::framework::saas::gas_ledger_record,
    "saas_gas_ledger",
    CNETMOD_FIELD(id, "id", bigint, PK | AUTO_INC),
    CNETMOD_FIELD(reservation_id, "reservation_id", varchar),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(debit_account, "debit_account", varchar),
    CNETMOD_FIELD(credit_account, "credit_account", varchar),
    CNETMOD_FIELD(amount, "amount", bigint),
    CNETMOD_FIELD(reference, "reference", varchar),
    CNETMOD_FIELD(settled_at_ms, "settled_at_ms", bigint))

export namespace cnetboot::framework::saas {

class mysql_gas_ledger_writer
{
public:
    explicit mysql_gas_ledger_writer(
        cnetmod::application::managed_repository<gas_ledger_record> ledger) noexcept;

    [[nodiscard]] auto append(const ledger_entry& entry) -> cnetmod::task<std::expected<void, std::string>>;

private:
    cnetmod::application::managed_repository<gas_ledger_record> ledger_;
};

} // namespace cnetboot::framework::saas
