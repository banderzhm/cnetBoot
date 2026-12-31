module cnetboot.billing.mapper.billing_mapper;

import std;
import cnetboot.billing.mapper.transaction_parameters;
import cnetboot.framework.db.mysql_statements;
import cnetboot.framework.error;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.mysql;
import cnetboot.framework.time;
import cnetboot.framework.transaction.mysql;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.mapper.settlement_mapper;

namespace {
auto refund_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "RefundMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::billing {
using cnetboot::framework::now_ms;

auto billing_mapper::attach_receipt(cnetmod::application::mysql_service& mysql, const refund_record& ref)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql.acquire();
    if (!conn)
        co_return std::unexpected{conn.error().message()};
    cnetmod::orm::param_context link_provider_args;
    link_provider_args.set("externalRefundId", ref.external_refund_id);
    link_provider_args.set("refundId", ref.refund_id);
    link_provider_args.set("tenantId", ref.tenant_id);
    auto saved = co_await refund_sql().execute(
        conn->get(),
        "RefundMapper.linkProvider",
        std::move(link_provider_args));
    if (!saved.ok())
        co_return std::unexpected{saved.error_msg};
    co_return {};
}

auto billing_mapper::reserve_refund(
    cnetmod::application::mysql_service& mysql,
    const refund_record& ref,
    const invoice_record& inv) -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
{
    namespace tx = cnetboot::framework::transaction;
    using cnetboot::framework::error::error_code;
    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};
    tx::transaction_report report;
    bool conflict = false;
    auto saved = co_await uow.execute<void>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>> {
            auto* conn = backend.connection();
            if (!conn)
                co_return std::unexpected{std::string{"missing refund connection"}};
            // Serialize refunds per invoice. A stale node must refresh before
            // it may settle another partial refund using its local snapshot.
            cnetmod::orm::param_context reserve_args;
            reserve_args.set("amountMinor", ref.amount.minor);
            reserve_args.set("invoiceId", ref.invoice_id);
            reserve_args.set("tenantId", ref.tenant_id);
            reserve_args.set("refundedMinor", inv.refunded_minor);
            reserve_args.set("capturedMinor", inv.captured_minor);
            auto held = co_await refund_sql().execute(
                *conn,
                "RefundMapper.reserve",
                std::move(reserve_args));
            if (!held.ok())
                co_return std::unexpected{held.error_msg};
            if (held.affected_rows != 1)
            {
                conflict = true;
                co_return std::unexpected{std::string{"refund balance changed"}};
            }
            const auto now = now_ms();
            {
                const auto r = co_await refund_sql().execute(
                    *conn,
                    "RefundMapper.insertRefund",
                    transaction_parameters(ref, now));
                conflict = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            co_return {};
        },
        &report);
    if (report.state == tx::transaction_state::commit_unknown)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (conflict)
        co_return std::unexpected{error_code::request_idempotency_conflict};
    if (!saved)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return {};
}

} // namespace cnetboot::billing
