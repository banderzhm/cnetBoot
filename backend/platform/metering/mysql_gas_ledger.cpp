module cnetboot.platform.metering.mysql_ledger;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.saas.gas_meter;

namespace cnetboot::framework::saas {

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
