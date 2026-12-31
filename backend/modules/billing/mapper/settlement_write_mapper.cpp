module;

#include <cnetmod/orm.hpp>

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
import cnetboot.framework.outbox.mysql;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.transaction.mysql;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.mapper.settlement_mapper;

namespace cnetboot::billing {
struct locked_invoice_row
{
    std::string status;
    std::int64_t refunded_minor{};
    std::int64_t pending_refund_minor{};
    std::int64_t captured_minor{};
};

} // namespace cnetboot::billing

CNETMOD_PROJECTION(
    cnetboot::billing::locked_invoice_row,
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(refunded_minor, "refunded_minor", bigint),
    CNETMOD_FIELD(pending_refund_minor, "pending_refund_minor", bigint),
    CNETMOD_FIELD(captured_minor, "captured_minor", bigint))

namespace {
auto settlement_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "SettlementMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::billing {
using cnetboot::framework::now_ms;

auto billing_mapper::commit_settlement_tx(
    cnetmod::application::mysql_service& mysql,
    const settlement_commit_bundle& bundle) -> cnetmod::task<std::expected<bool, std::string>>
{
    namespace tx = cnetboot::framework::transaction;

    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};

    co_return co_await uow.execute<bool>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<bool, std::string>> {
            auto* conn = backend.connection();
            if (conn == nullptr)
                co_return std::unexpected{std::string{"missing active mysql transaction connection"}};

            const auto now = now_ms();

            // 1. Atomic cross-instance payment-fact deduplication via primary key.
            cnetmod::orm::param_context deduplicate_args;
            deduplicate_args.set("railName", bundle.fact.rail_name);
            deduplicate_args.set("providerEventId", bundle.fact.provider_event_id);
            deduplicate_args.set("factKind", std::string{to_string(bundle.fact.kind)});
            deduplicate_args.set("invoiceId", bundle.fact.invoice_id);
            deduplicate_args.set(
                "processedMs",
                bundle.fact.occurred_at_ms > 0 ? bundle.fact.occurred_at_ms : now);
            const auto dedup_res = co_await settlement_sql().execute(
                *conn,
                "SettlementMapper.deduplicate",
                std::move(deduplicate_args));
            if (!dedup_res.ok())
                co_return std::unexpected{dedup_res.error_msg};
            if (dedup_res.affected_rows == 0)
                co_return false;

            if (!bundle.applied)
                co_return true;

            // Lock the authoritative state before applying a local plan. A
            // delayed webhook must not reset a newer refund or payment.
            if (bundle.invoice)
            {
                const auto& inv = *bundle.invoice;
                cnetmod::orm::param_context lock_invoice_args;
                lock_invoice_args.set("invoiceId", inv.invoice_id);
                lock_invoice_args.set("tenantId", inv.tenant_id);
                const auto row = co_await settlement_sql().select<locked_invoice_row>(
                    *conn,
                    "SettlementMapper.lockInvoice",
                    std::move(lock_invoice_args));
                if (!row || row->size() != 1)
                    co_return std::unexpected{std::string{"missing settlement invoice"}};
                const auto& previous = row->front();
                if (bundle.fact.is_refund())
                {
                    const auto amount = bundle.refund ? bundle.refund->amount.minor
                                                      : bundle.fact.amount.minor;
                    const auto delta = bundle.fact.kind == payment_fact_kind::refund_succeeded ? amount : 0;
                    if ((previous.status != "paid" && previous.status != "partially_refunded") ||
                        previous.captured_minor != inv.captured_minor ||
                        previous.refunded_minor != inv.refunded_minor - delta ||
                        previous.pending_refund_minor != (bundle.refund ? amount : 0))
                        co_return std::unexpected{std::string{"stale refund balance"}};
                    if (bundle.refund)
                    {
                        cnetmod::orm::param_context lock_refund_args;
                        lock_refund_args.set("invoiceId", inv.invoice_id);
                        lock_refund_args.set("refundId", bundle.refund->refund_id);
                        lock_refund_args.set("amountMinor", amount);
                        const auto held = co_await settlement_sql().execute(
                            *conn,
                            "SettlementMapper.lockRefund",
                            std::move(lock_refund_args));
                        if (!held.ok() || held.rows.empty())
                            co_return std::unexpected{std::string{"refund no longer pending"}};
                    }
                }
                else if (previous.status != "open")
                    co_return std::unexpected{std::string{"invoice already settled"}};
            }

            // 2. Invoice upsert inside the same transaction.
            if (bundle.invoice)
            {
                const auto& inv = *bundle.invoice;
                const auto r = co_await settlement_sql().execute(
                    *conn,
                    "SettlementMapper.saveInvoice",
                    transaction_parameters(inv, now));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 3. Subscription upsert inside the same transaction.
            if (bundle.subscription)
            {
                const auto& sub = *bundle.subscription;
                const auto r = co_await settlement_sql().execute(
                    *conn,
                    "SettlementMapper.saveSubscription",
                    transaction_parameters(sub, now));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 4. Refund upsert inside the same transaction.
            if (bundle.refund)
            {
                const auto& ref = *bundle.refund;
                const auto r = co_await settlement_sql().execute(
                    *conn,
                    "SettlementMapper.saveRefund",
                    transaction_parameters(ref, now));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 5. Double-entry ledger journal append inside the same transaction.
            if (bundle.journal)
            {
                const auto& j = *bundle.journal;
                cnetmod::orm::param_context append_ledger_args;
                append_ledger_args.set("journalId", j.journal_id);
                append_ledger_args.set("tenantId", j.tenant_id);
                append_ledger_args.set("debitAccount", j.debit_account);
                append_ledger_args.set("creditAccount", j.credit_account);
                append_ledger_args.set("amountMinor", j.amount.minor);
                append_ledger_args.set("currency", j.amount.currency);
                append_ledger_args.set("reference", j.reference);
                append_ledger_args.set("createdAtMs", j.created_at_ms);
                const auto r = co_await settlement_sql().execute(
                    *conn,
                    "SettlementMapper.appendLedger",
                    std::move(append_ledger_args));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 6. Tenant capsule entitlement update inside the same transaction
            //    (delegated to mysql_tenant_capsule_sync::save_on — single source of truth).
            if (bundle.capsule)
            {
                const auto saved_cap =
                    co_await cnetboot::framework::saas::mysql_tenant_capsule_sync::save_on(
                        *conn,
                        *bundle.capsule);
                if (!saved_cap)
                    co_return std::unexpected{saved_cap.error()};
            }

            // 7. Transactional outbox event append inside the same transaction
            //    (delegated to mysql_outbox_store::append_on — single source of truth).
            if (bundle.outbox)
            {
                auto ev = *bundle.outbox;
                if (ev.next_attempt_at_ms <= 0)
                    ev.next_attempt_at_ms = now;
                const auto saved_outbox =
                    co_await cnetboot::framework::outbox::mysql_outbox_store::append_on(*conn, ev);
                if (!saved_outbox)
                    co_return std::unexpected{saved_outbox.error()};
            }

            co_return true;
        },
        bundle.outcome.get());
}

} // namespace cnetboot::billing
