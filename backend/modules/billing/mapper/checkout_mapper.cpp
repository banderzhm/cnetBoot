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
import cnetboot.framework.transaction.mysql;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.billing_records;
import cnetboot.billing.mapper.settlement_mapper;

namespace cnetboot::billing {
struct checkout_attempt_row
{
    std::string return_url;
    std::string checkout_url;
    std::string qr_code_url;
};

} // namespace cnetboot::billing

CNETMOD_PROJECTION(
    cnetboot::billing::checkout_attempt_row,
    CNETMOD_FIELD(return_url, "return_url", varchar),
    CNETMOD_FIELD(checkout_url, "checkout_url", varchar),
    CNETMOD_FIELD(qr_code_url, "qr_code_url", varchar))

namespace {
auto checkout_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "CheckoutMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::billing {
using cnetboot::framework::now_ms;

auto billing_mapper::begin_checkout(
    cnetmod::application::mysql_service& mysql,
    const invoice_record& inv,
    std::string_view return_url,
    bool replay)
    -> cnetmod::task<std::expected<std::optional<checkout_session>, cnetboot::framework::error::error_code>>
{
    using cnetboot::framework::error::error_code;
    auto conn = co_await mysql.acquire();
    if (!conn)
        co_return std::unexpected{error_code::upstream_unavailable};
    if (replay)
    {
        cnetmod::orm::param_context replay_args;
        replay_args.set("invoiceId", inv.invoice_id);
        replay_args.set("tenantId", inv.tenant_id);
        auto row = co_await checkout_sql().select<checkout_attempt_row>(
            conn->get(),
            "CheckoutMapper.replay",
            std::move(replay_args));
        if (!row)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (row->empty() || row->front().return_url != return_url)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        co_return std::optional{checkout_session{
            .rail_name = inv.rail_name,
            .external_payment_id = inv.external_payment_id,
            .checkout_url = row->front().checkout_url,
            .qr_code_url = row->front().qr_code_url
        }};
    }
    cnetmod::orm::param_context claim_args;
    claim_args.set("tenantId", inv.tenant_id);
    claim_args.set("idempotencyKey", inv.idempotency_key);
    claim_args.set("invoiceId", inv.invoice_id);
    claim_args.set("returnUrl", std::string{return_url});
    claim_args.set("nowMs", now_ms());
    auto claimed = co_await checkout_sql().execute(
        conn->get(),
        "CheckoutMapper.claim",
        std::move(claim_args));
    if (!claimed.ok())
        co_return std::unexpected{
            claimed.error_code == 1062 ? error_code::request_idempotency_conflict
                                       : error_code::upstream_unavailable
        };
    co_return std::optional<checkout_session>{};
}

auto billing_mapper::commit_checkout_tx(
    cnetmod::application::mysql_service& mysql,
    const invoice_record& inv,
    const subscription_record& sub,
    const checkout_session& session)
    -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
{
    namespace tx = cnetboot::framework::transaction;
    using cnetboot::framework::error::error_code;
    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};
    bool duplicate = false;
    tx::transaction_report report;
    auto saved = co_await uow.execute<void>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>> {
            auto* conn = backend.connection();
            if (!conn)
                co_return std::unexpected{std::string{"missing checkout connection"}};
            const auto now = now_ms();
            // Strict inserts. A concurrent owner of the same tenant/key must
            // roll back this subscription instead of updating the winner.
            {
                const auto r = co_await checkout_sql().execute(
                    *conn,
                    "CheckoutMapper.insertSubscription",
                    transaction_parameters(sub, now));
                duplicate = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            {
                const auto r = co_await checkout_sql().execute(
                    *conn,
                    "CheckoutMapper.insertInvoice",
                    transaction_parameters(inv, now));
                duplicate = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            cnetmod::orm::param_context publish_args;
            publish_args.set("checkoutUrl", session.checkout_url);
            publish_args.set("qrCodeUrl", session.qr_code_url);
            publish_args.set("invoiceId", inv.invoice_id);
            publish_args.set("tenantId", inv.tenant_id);
            publish_args.set("idempotencyKey", inv.idempotency_key);
            auto recorded = co_await checkout_sql().execute(
                *conn,
                "CheckoutMapper.publish",
                std::move(publish_args));
            if (!recorded.ok() || recorded.affected_rows != 1)
                co_return std::unexpected{std::string{"missing checkout reservation"}};
            co_return {};
        },
        &report);
    if (report.state == tx::transaction_state::commit_unknown)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (duplicate)
        co_return std::unexpected{error_code::request_idempotency_conflict};
    if (!saved)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return {};
}

} // namespace cnetboot::billing
