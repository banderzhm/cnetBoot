module cnetboot.billing.mapper;

import std;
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
import cnetboot.billing.domain.records;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;

namespace cnetboot::billing {
namespace {

using cnetboot::framework::now_ms;

[[nodiscard]] auto parse_invoice_status(std::string_view s) noexcept -> invoice_status
{
    if (s == "paid") return invoice_status::paid;
    if (s == "partially_refunded") return invoice_status::partially_refunded;
    if (s == "refunded") return invoice_status::refunded;
    if (s == "voided") return invoice_status::voided;
    return invoice_status::open;
}

[[nodiscard]] auto parse_subscription_status(std::string_view s) noexcept -> subscription_status
{
    if (s == "active") return subscription_status::active;
    if (s == "past_due") return subscription_status::past_due;
    if (s == "canceled") return subscription_status::canceled;
    return subscription_status::trialing;
}

[[nodiscard]] auto parse_refund_status(std::string_view s) noexcept -> refund_status
{
    if (s == "succeeded") return refund_status::succeeded;
    if (s == "failed") return refund_status::failed;
    return refund_status::pending;
}

[[nodiscard]] auto parse_clawback_policy(std::string_view s) noexcept -> clawback_policy
{
    if (s == "period_end_downgrade") return clawback_policy::period_end_downgrade;
    if (s == "pro_rata_gas_only") return clawback_policy::pro_rata_gas_only;
    return clawback_policy::immediate_downgrade;
}

[[nodiscard]] auto clawback_policy_name(clawback_policy p) noexcept -> std::string_view
{
    switch (p)
    {
    case clawback_policy::period_end_downgrade: return "period_end_downgrade";
    case clawback_policy::pro_rata_gas_only: return "pro_rata_gas_only";
    case clawback_policy::immediate_downgrade: return "immediate_downgrade";
    }
    return "immediate_downgrade";
}

[[nodiscard]] auto fact_kind_name(payment_fact_kind k) noexcept -> std::string_view
{
    switch (k)
    {
    case payment_fact_kind::payment_succeeded: return "payment_succeeded";
    case payment_fact_kind::payment_failed: return "payment_failed";
    case payment_fact_kind::refund_succeeded: return "refund_succeeded";
    case payment_fact_kind::refund_failed: return "refund_failed";
    case payment_fact_kind::subscription_renewed: return "subscription_renewed";
    case payment_fact_kind::subscription_canceled: return "subscription_canceled";
    case payment_fact_kind::dispute_opened: return "dispute_opened";
    }
    return "unknown";
}

[[nodiscard]] auto to_refund(const billing_refund_record& r) -> refund_record
{
    return refund_record{
        .refund_id = r.refund_id,
        .invoice_id = r.invoice_id,
        .tenant_id = r.tenant_id,
        .status = parse_refund_status(r.status),
        .amount = {.minor = r.amount_minor, .currency = r.currency},
        .rail_name = r.rail_name,
        .external_refund_id = r.external_refund_id,
        .reason = r.reason,
        .clawback = parse_clawback_policy(r.clawback_policy),
        .idempotency_key = r.idempotency_key,
    };
}

} // namespace

billing_mapper::billing_mapper(
    cnetmod::application::managed_repository<billing_invoice_record> invoices,
    cnetmod::application::managed_repository<billing_subscription_record> subscriptions,
    cnetmod::application::managed_repository<billing_refund_record> refunds,
    cnetmod::application::managed_repository<billing_journal_record> journals,
    cnetmod::application::managed_repository<billing_payment_fact_record> payment_facts) noexcept
    : invoices_{std::move(invoices)},
      subscriptions_{std::move(subscriptions)},
      refunds_{std::move(refunds)},
      journals_{std::move(journals)},
      payment_facts_{std::move(payment_facts)}
{
}

auto billing_mapper::save_invoice(const invoice_record& inv)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms();
    billing_invoice_record row{
        .invoice_id = inv.invoice_id,
        .tenant_id = inv.tenant_id,
        .subscription_id = inv.subscription_id,
        .plan_id = inv.plan_id,
        .status = std::string{to_string(inv.status)},
        .amount_minor = inv.amount.minor,
        .captured_minor = inv.captured_minor,
        .refunded_minor = inv.refunded_minor,
        .pending_refund_minor = inv.pending_refund_minor,
        .currency = inv.amount.currency,
        .rail_name = inv.rail_name,
        .external_payment_id = inv.external_payment_id,
        .idempotency_key = inv.idempotency_key,
        .created_at_ms = now,
        .paid_at_ms = inv.status == invoice_status::paid ? now : 0,
    };
    const auto res = co_await invoices_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::save_subscription(const subscription_record& sub)
    -> cnetmod::task<std::expected<void, std::string>>
{
    billing_subscription_record row{
        .subscription_id = sub.subscription_id,
        .tenant_id = sub.tenant_id,
        .plan_id = sub.plan_id,
        .status = std::string{to_string(sub.status)},
        .rail_name = sub.rail_name,
        .current_period_start_ms = sub.current_period_start_ms,
        .current_period_end_ms = sub.current_period_end_ms,
        .cancel_at_period_end = sub.cancel_at_period_end ? 1 : 0,
        .updated_at_ms = now_ms(),
    };
    const auto res = co_await subscriptions_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::save_refund(const refund_record& ref)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto now = now_ms();
    billing_refund_record row{
        .refund_id = ref.refund_id,
        .invoice_id = ref.invoice_id,
        .tenant_id = ref.tenant_id,
        .status = std::string{to_string(ref.status)},
        .amount_minor = ref.amount.minor,
        .currency = ref.amount.currency,
        .rail_name = ref.rail_name,
        .external_refund_id = ref.external_refund_id,
        .reason = ref.reason,
        .idempotency_key = ref.idempotency_key,
        .created_at_ms = now,
        .settled_at_ms = ref.status == refund_status::succeeded ? now : 0,
    };
    const auto res = co_await refunds_.save_or_update(row);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto billing_mapper::append_journal(const journal_entry& entry)
    -> cnetmod::task<std::expected<void, std::string>>
{
    billing_journal_record row{
        .journal_id = entry.journal_id,
        .tenant_id = entry.tenant_id,
        .debit_account = entry.debit_account,
        .credit_account = entry.credit_account,
        .amount_minor = entry.amount.minor,
        .currency = entry.amount.currency,
        .reference = entry.reference,
        .created_at_ms = entry.created_at_ms,
    };
    const auto saved = co_await journals_.save(row);
    if (!saved.ok())
        co_return std::unexpected{saved.error_msg};
    co_return {};
}

auto billing_mapper::record_payment_fact(const payment_fact& fact)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    cnetmod::orm::query_wrapper<billing_payment_fact_record> q;
    q.eq(&billing_payment_fact_record::rail_name, fact.rail_name)
        .eq(&billing_payment_fact_record::provider_event_id, fact.provider_event_id)
        .limit(1);
    const auto existing = co_await payment_facts_.list(q);
    if (!existing.ok())
        co_return std::unexpected{existing.error_msg};
    if (!existing.data.empty())
        co_return false;

    billing_payment_fact_record row{
        .rail_name = fact.rail_name,
        .provider_event_id = fact.provider_event_id,
        .fact_kind = std::string{fact_kind_name(fact.kind)},
        .invoice_id = fact.invoice_id,
        .processed_at_ms = fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms(),
    };
    const auto saved = co_await payment_facts_.save(row);
    if (!saved.ok())
    {
        // Primary key race between two instances -> treat duplicate entry as deduplicated.
        if (saved.error_msg.contains("Duplicate") || saved.error_msg.contains("1062"))
            co_return false;
        co_return std::unexpected{saved.error_msg};
    }
    co_return true;
}

auto billing_mapper::lookup_checkout(cnetmod::application::mysql_service& mysql,
    std::string_view tenant, std::string_view key, std::string_view return_url)
    -> cnetmod::task<std::expected<std::optional<checkout_result>, cnetboot::framework::error::error_code>>
{
    using cnetboot::framework::error::error_code;
    using pv = cnetmod::mysql::param_value;
    auto conn = co_await mysql.acquire();
    if (!conn) co_return std::unexpected{error_code::upstream_unavailable};
    // Anchor on the invoice so a legacy invoice without a recorded session
    // cannot be mistaken for a fresh key. All three reads share one snapshot.
    auto rows = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "SELECT i.invoice_id,i.tenant_id,i.idempotency_key,i.subscription_id,i.plan_id,i.status,"
        "i.amount_minor,i.currency,i.captured_minor,i.refunded_minor,i.pending_refund_minor,"
        "i.rail_name,i.external_payment_id,s.status,s.current_period_start_ms,s.current_period_end_ms,"
        "s.cancel_at_period_end,a.return_url,a.checkout_url,a.qr_code_url "
        "FROM billing_invoice i LEFT JOIN billing_subscription s ON s.subscription_id=i.subscription_id "
        "AND s.tenant_id=i.tenant_id AND s.plan_id=i.plan_id AND s.rail_name=i.rail_name "
        "LEFT JOIN billing_checkout_attempt a ON a.invoice_id=i.invoice_id AND a.tenant_id=i.tenant_id "
        "AND a.idempotency_key=i.idempotency_key WHERE i.tenant_id={} AND i.idempotency_key={}",
        {pv::from_string(std::string{tenant}), pv::from_string(std::string{key})}));
    if (!rows.ok()) co_return std::unexpected{error_code::upstream_unavailable};
    if (rows.rows.empty()) co_return std::optional<checkout_result>{};
    const auto& r = rows.rows.front();
    if (r[5].get_string() != "open" || r[13].is_null() || r[17].is_null() ||
        r[17].get_string() != return_url || r[18].is_null())
        co_return std::unexpected{error_code::request_idempotency_conflict};
    auto text = [&](std::size_t n) { return std::string{r[n].get_string()}; };
    checkout_result out;
    out.invoice = invoice_record{
        .invoice_id = text(0), .tenant_id = text(1), .subscription_id = text(3),
        .plan_id = text(4), .status = invoice_status::open,
        .amount = {.minor = r[6].get_int64(), .currency = text(7)},
        .captured_minor = r[8].get_int64(), .refunded_minor = r[9].get_int64(),
        .pending_refund_minor = r[10].get_int64(), .rail_name = text(11),
        .external_payment_id = text(12), .idempotency_key = text(2)};
    out.subscription = subscription_record{
        .subscription_id = text(3), .tenant_id = text(1), .plan_id = text(4),
        .status = parse_subscription_status(r[13].get_string()), .rail_name = text(11),
        .current_period_start_ms = r[14].get_int64(), .current_period_end_ms = r[15].get_int64(),
        .cancel_at_period_end = r[16].get_int64() != 0};
    out.session = checkout_session{.rail_name = text(11), .external_payment_id = text(12),
        .checkout_url = text(18), .qr_code_url = text(19)};
    co_return std::optional{std::move(out)};
}

auto billing_mapper::begin_checkout(cnetmod::application::mysql_service& mysql,
    const invoice_record& inv, std::string_view return_url, bool replay)
    -> cnetmod::task<std::expected<std::optional<checkout_session>, cnetboot::framework::error::error_code>>
{
    using cnetboot::framework::error::error_code;
    using pv = cnetmod::mysql::param_value;
    auto conn = co_await mysql.acquire();
    if (!conn) co_return std::unexpected{error_code::upstream_unavailable};
    if (replay)
    {
        auto row = co_await (*conn)->execute(cnetmod::mysql::with_params(
            "SELECT a.return_url,a.checkout_url,a.qr_code_url FROM billing_checkout_attempt a "
            "JOIN billing_invoice i ON a.invoice_id=i.invoice_id WHERE a.invoice_id={} "
            "AND a.tenant_id={} AND i.status='open' AND a.checkout_url IS NOT NULL",
            {pv::from_string(inv.invoice_id), pv::from_string(inv.tenant_id)}));
        if (!row.ok()) co_return std::unexpected{error_code::upstream_unavailable};
        if (row.rows.empty() || row.rows.front()[0].get_string() != return_url)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        co_return std::optional{checkout_session{
            .rail_name = inv.rail_name, .external_payment_id = inv.external_payment_id,
            .checkout_url = std::string{row.rows.front()[1].get_string()},
            .qr_code_url = std::string{row.rows.front()[2].get_string()}}};
    }
    auto claimed = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "INSERT INTO billing_checkout_attempt (tenant_id,idempotency_key,invoice_id,return_url,created_at_ms) "
        "VALUES ({},{},{},{},{})",
        {pv::from_string(inv.tenant_id), pv::from_string(inv.idempotency_key),
         pv::from_string(inv.invoice_id), pv::from_string(std::string{return_url}), pv::from_int(now_ms())}));
    if (!claimed.ok()) co_return std::unexpected{claimed.error_code == 1062
        ? error_code::request_idempotency_conflict : error_code::upstream_unavailable};
    co_return std::optional<checkout_session>{};
}

auto billing_mapper::commit_checkout_tx(cnetmod::application::mysql_service& mysql,
    const invoice_record& inv, const subscription_record& sub, const checkout_session& session)
    -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
{
    namespace tx = cnetboot::framework::transaction;
    using cnetboot::framework::error::error_code;
    using pv = cnetmod::mysql::param_value;
    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};
    bool duplicate = false;
    tx::transaction_report report;
    auto saved = co_await uow.execute<void>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>>
        {
            auto* conn = backend.connection();
            if (!conn) co_return std::unexpected{std::string{"missing checkout connection"}};
            const auto now = now_ms();
            // Strict inserts. A concurrent owner of the same tenant/key must
            // roll back this subscription instead of updating the winner.
            {
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_subscription "
                    "(subscription_id, tenant_id, plan_id, status, rail_name, "
                    "current_period_start_ms, current_period_end_ms, cancel_at_period_end, updated_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}) ",
                    {pv::from_string(sub.subscription_id),
                     pv::from_string(sub.tenant_id),
                     pv::from_string(sub.plan_id),
                     pv::from_string(std::string{to_string(sub.status)}),
                     pv::from_string(sub.rail_name),
                     pv::from_int(sub.current_period_start_ms),
                     pv::from_int(sub.current_period_end_ms),
                     pv::from_int(sub.cancel_at_period_end ? 1 : 0),
                     pv::from_int(now)}));
                duplicate = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            {
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_invoice "
                    "(invoice_id, tenant_id, subscription_id, plan_id, status, amount_minor, "
                    "captured_minor, refunded_minor, pending_refund_minor, currency, rail_name, "
                    "external_payment_id, idempotency_key, created_at_ms, paid_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}) ",
                    {pv::from_string(inv.invoice_id),
                     pv::from_string(inv.tenant_id),
                     pv::from_string(inv.subscription_id),
                     pv::from_string(inv.plan_id),
                     pv::from_string(std::string{to_string(inv.status)}),
                     pv::from_int(inv.amount.minor),
                     pv::from_int(inv.captured_minor),
                     pv::from_int(inv.refunded_minor),
                     pv::from_int(inv.pending_refund_minor),
                     pv::from_string(inv.amount.currency),
                     pv::from_string(inv.rail_name),
                     pv::from_string(inv.external_payment_id),
                     pv::from_string(inv.idempotency_key),
                     pv::from_int(now),
                     pv::from_int(inv.status == invoice_status::paid ? now : 0)}));
                duplicate = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            auto recorded = co_await conn->execute(cnetmod::mysql::with_params(
                "UPDATE billing_checkout_attempt SET checkout_url={}, qr_code_url={} "
                "WHERE invoice_id={} AND tenant_id={} AND idempotency_key={} AND checkout_url IS NULL",
                {pv::from_string(session.checkout_url), pv::from_string(session.qr_code_url),
                 pv::from_string(inv.invoice_id), pv::from_string(inv.tenant_id), pv::from_string(inv.idempotency_key)}));
            if (!recorded.ok() || recorded.affected_rows != 1)
                co_return std::unexpected{std::string{"missing checkout reservation"}};
            co_return {};
        }, &report);
    if (report.state == tx::transaction_state::commit_unknown)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (duplicate) co_return std::unexpected{error_code::request_idempotency_conflict};
    if (!saved) co_return std::unexpected{error_code::upstream_unavailable};
    co_return {};
}

auto billing_mapper::refund_by_key(std::string_view tenant, std::string_view key)
    -> cnetmod::task<std::expected<std::optional<refund_record>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_refund_record> q;
    q.eq(&billing_refund_record::tenant_id, std::string{tenant})
        .eq(&billing_refund_record::idempotency_key, std::string{key}).limit(1);
    auto rows = co_await refunds_.list(q);
    if (!rows.ok()) co_return std::unexpected{rows.error_msg};
    if (rows.data.empty()) co_return std::optional<refund_record>{};
    co_return std::optional{to_refund(rows.data.front())};
}

auto billing_mapper::attach_receipt(cnetmod::application::mysql_service& mysql, const refund_record& ref)
    -> cnetmod::task<std::expected<void, std::string>>
{
    using pv = cnetmod::mysql::param_value;
    auto conn = co_await mysql.acquire();
    if (!conn) co_return std::unexpected{conn.error().message()};
    auto saved = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "UPDATE billing_refund SET external_refund_id={} WHERE refund_id={} AND tenant_id={}",
        {pv::from_string(ref.external_refund_id), pv::from_string(ref.refund_id), pv::from_string(ref.tenant_id)}));
    if (!saved.ok()) co_return std::unexpected{saved.error_msg};
    co_return {};
}

auto billing_mapper::reserve_refund(cnetmod::application::mysql_service& mysql,
    const refund_record& ref, const invoice_record& inv)
    -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>
{
    namespace tx = cnetboot::framework::transaction;
    using cnetboot::framework::error::error_code;
    using pv = cnetmod::mysql::param_value;
    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};
    tx::transaction_report report;
    bool conflict = false;
    auto saved = co_await uow.execute<void>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>>
        {
            auto* conn = backend.connection();
            if (!conn) co_return std::unexpected{std::string{"missing refund connection"}};
            // Serialize refunds per invoice. A stale node must refresh before
            // it may settle another partial refund using its local snapshot.
            auto held = co_await conn->execute(cnetmod::mysql::with_params(
                "UPDATE billing_invoice SET pending_refund_minor={} WHERE invoice_id={} AND tenant_id={} "
                "AND status IN ('paid','partially_refunded') AND pending_refund_minor=0 "
                "AND refunded_minor={} AND captured_minor={} AND captured_minor-refunded_minor >= {}",
                {pv::from_int(ref.amount.minor), pv::from_string(ref.invoice_id), pv::from_string(ref.tenant_id),
                 pv::from_int(inv.refunded_minor), pv::from_int(inv.captured_minor), pv::from_int(ref.amount.minor)}));
            if (!held.ok()) co_return std::unexpected{held.error_msg};
            if (held.affected_rows != 1)
            {
                conflict = true;
                co_return std::unexpected{std::string{"refund balance changed"}};
            }
            const auto now = now_ms();
            {
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_refund "
                    "(refund_id, invoice_id, tenant_id, status, amount_minor, currency, rail_name, "
                    "external_refund_id, reason, clawback_policy, idempotency_key, created_at_ms, settled_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}) ",
                    {pv::from_string(ref.refund_id),
                     pv::from_string(ref.invoice_id),
                     pv::from_string(ref.tenant_id),
                     pv::from_string(std::string{to_string(ref.status)}),
                     pv::from_int(ref.amount.minor),
                     pv::from_string(ref.amount.currency),
                     pv::from_string(ref.rail_name),
                     pv::from_string(ref.external_refund_id),
                     pv::from_string(ref.reason),
                     pv::from_string(std::string{clawback_policy_name(ref.clawback)}),
                     pv::from_string(ref.idempotency_key),
                     pv::from_int(now),
                     pv::from_int(ref.status == refund_status::succeeded ? now : 0)}));
                conflict = r.error_code == 1062;
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }
            co_return {};
        }, &report);
    if (report.state == tx::transaction_state::commit_unknown)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (conflict) co_return std::unexpected{error_code::request_idempotency_conflict};
    if (!saved) co_return std::unexpected{error_code::upstream_unavailable};
    co_return {};
}

auto billing_mapper::commit_settlement_tx(
    cnetmod::application::mysql_service& mysql,
    const settlement_commit_bundle& bundle)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    namespace tx = cnetboot::framework::transaction;
    using pv = cnetmod::mysql::param_value;

    tx::mysql_transaction_backend backend{mysql};
    tx::unit_of_work uow{backend};

    co_return co_await uow.execute<bool>(
        [&](tx::transaction_scope&) -> cnetmod::task<std::expected<bool, std::string>>
        {
            auto* conn = backend.connection();
            if (conn == nullptr)
                co_return std::unexpected{std::string{"missing active mysql transaction connection"}};

            const auto now = now_ms();

            // 1. Atomic cross-instance payment-fact deduplication via primary key.
            const auto dedup_res = co_await conn->execute(cnetmod::mysql::with_params(
                "INSERT IGNORE INTO billing_payment_fact_dedup "
                "(rail_name, provider_event_id, fact_kind, invoice_id, processed_at_ms) "
                "VALUES ({}, {}, {}, {}, {})",
                {pv::from_string(bundle.fact.rail_name),
                 pv::from_string(bundle.fact.provider_event_id),
                 pv::from_string(std::string{fact_kind_name(bundle.fact.kind)}),
                 pv::from_string(bundle.fact.invoice_id),
                 pv::from_int(bundle.fact.occurred_at_ms > 0 ? bundle.fact.occurred_at_ms : now)}));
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
                const auto row = co_await conn->execute(cnetmod::mysql::with_params(
                    "SELECT status,refunded_minor,pending_refund_minor,captured_minor FROM billing_invoice "
                    "WHERE invoice_id={} AND tenant_id={} FOR UPDATE",
                    {pv::from_string(inv.invoice_id), pv::from_string(inv.tenant_id)}));
                if (!row.ok() || row.rows.empty())
                    co_return std::unexpected{std::string{"missing settlement invoice"}};
                const auto& previous = row.rows.front();
                if (bundle.fact.kind == payment_fact_kind::refund_succeeded ||
                    bundle.fact.kind == payment_fact_kind::refund_failed)
                {
                    const auto amount = bundle.refund ? bundle.refund->amount.minor : bundle.fact.amount.minor;
                    const auto delta = bundle.fact.kind == payment_fact_kind::refund_succeeded ? amount : 0;
                    if ((previous[0].get_string() != "paid" && previous[0].get_string() != "partially_refunded") ||
                        previous[3].get_int64() != inv.captured_minor ||
                        previous[1].get_int64() != inv.refunded_minor - delta ||
                        previous[2].get_int64() != (bundle.refund ? amount : 0))
                        co_return std::unexpected{std::string{"stale refund balance"}};
                    if (bundle.refund)
                    {
                        const auto held = co_await conn->execute(cnetmod::mysql::with_params(
                            "SELECT refund_id FROM billing_refund WHERE invoice_id={} AND refund_id={} "
                            "AND status='pending' AND amount_minor={} FOR UPDATE",
                            {pv::from_string(inv.invoice_id), pv::from_string(bundle.refund->refund_id),
                             pv::from_int(amount)}));
                        if (!held.ok() || held.rows.empty())
                            co_return std::unexpected{std::string{"refund no longer pending"}};
                    }
                }
                else if (previous[0].get_string() != "open")
                    co_return std::unexpected{std::string{"invoice already settled"}};
            }

            // 2. Invoice upsert inside the same transaction.
            if (bundle.invoice)
            {
                const auto& inv = *bundle.invoice;
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_invoice "
                    "(invoice_id, tenant_id, subscription_id, plan_id, status, amount_minor, "
                    "captured_minor, refunded_minor, pending_refund_minor, currency, rail_name, "
                    "external_payment_id, idempotency_key, created_at_ms, paid_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}) "
                    "ON DUPLICATE KEY UPDATE status=VALUES(status), captured_minor=VALUES(captured_minor), "
                    "refunded_minor=VALUES(refunded_minor), pending_refund_minor=VALUES(pending_refund_minor), "
                    "external_payment_id=VALUES(external_payment_id), paid_at_ms=VALUES(paid_at_ms)",
                    {pv::from_string(inv.invoice_id),
                     pv::from_string(inv.tenant_id),
                     pv::from_string(inv.subscription_id),
                     pv::from_string(inv.plan_id),
                     pv::from_string(std::string{to_string(inv.status)}),
                     pv::from_int(inv.amount.minor),
                     pv::from_int(inv.captured_minor),
                     pv::from_int(inv.refunded_minor),
                     pv::from_int(inv.pending_refund_minor),
                     pv::from_string(inv.amount.currency),
                     pv::from_string(inv.rail_name),
                     pv::from_string(inv.external_payment_id),
                     pv::from_string(inv.idempotency_key),
                     pv::from_int(now),
                     pv::from_int(inv.status == invoice_status::paid ? now : 0)}));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 3. Subscription upsert inside the same transaction.
            if (bundle.subscription)
            {
                const auto& sub = *bundle.subscription;
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_subscription "
                    "(subscription_id, tenant_id, plan_id, status, rail_name, "
                    "current_period_start_ms, current_period_end_ms, cancel_at_period_end, updated_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}) "
                    "ON DUPLICATE KEY UPDATE plan_id=VALUES(plan_id), status=VALUES(status), "
                    "current_period_start_ms=VALUES(current_period_start_ms), "
                    "current_period_end_ms=VALUES(current_period_end_ms), "
                    "cancel_at_period_end=VALUES(cancel_at_period_end), updated_at_ms=VALUES(updated_at_ms)",
                    {pv::from_string(sub.subscription_id),
                     pv::from_string(sub.tenant_id),
                     pv::from_string(sub.plan_id),
                     pv::from_string(std::string{to_string(sub.status)}),
                     pv::from_string(sub.rail_name),
                     pv::from_int(sub.current_period_start_ms),
                     pv::from_int(sub.current_period_end_ms),
                     pv::from_int(sub.cancel_at_period_end ? 1 : 0),
                     pv::from_int(now)}));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 4. Refund upsert inside the same transaction.
            if (bundle.refund)
            {
                const auto& ref = *bundle.refund;
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_refund "
                    "(refund_id, invoice_id, tenant_id, status, amount_minor, currency, rail_name, "
                    "external_refund_id, reason, clawback_policy, idempotency_key, created_at_ms, settled_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}) "
                    "ON DUPLICATE KEY UPDATE status=VALUES(status), "
                    "external_refund_id=VALUES(external_refund_id), settled_at_ms=VALUES(settled_at_ms)",
                    {pv::from_string(ref.refund_id),
                     pv::from_string(ref.invoice_id),
                     pv::from_string(ref.tenant_id),
                     pv::from_string(std::string{to_string(ref.status)}),
                     pv::from_int(ref.amount.minor),
                     pv::from_string(ref.amount.currency),
                     pv::from_string(ref.rail_name),
                     pv::from_string(ref.external_refund_id),
                     pv::from_string(ref.reason),
                     pv::from_string(std::string{clawback_policy_name(ref.clawback)}),
                     pv::from_string(ref.idempotency_key),
                     pv::from_int(now),
                     pv::from_int(ref.status == refund_status::succeeded ? now : 0)}));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 5. Double-entry ledger journal append inside the same transaction.
            if (bundle.journal)
            {
                const auto& j = *bundle.journal;
                const auto r = co_await conn->execute(cnetmod::mysql::with_params(
                    "INSERT INTO billing_ledger_journal "
                    "(journal_id, tenant_id, debit_account, credit_account, amount_minor, "
                    "currency, reference, created_at_ms) "
                    "VALUES ({}, {}, {}, {}, {}, {}, {}, {})",
                    {pv::from_string(j.journal_id),
                     pv::from_string(j.tenant_id),
                     pv::from_string(j.debit_account),
                     pv::from_string(j.credit_account),
                     pv::from_int(j.amount.minor),
                     pv::from_string(j.amount.currency),
                     pv::from_string(j.reference),
                     pv::from_int(j.created_at_ms)}));
                if (!r.ok())
                    co_return std::unexpected{r.error_msg};
            }

            // 6. Tenant capsule entitlement update inside the same transaction
            //    (delegated to mysql_tenant_capsule_sync::save_on — single source of truth).
            if (bundle.capsule)
            {
                const auto saved_cap =
                    co_await cnetboot::framework::saas::mysql_tenant_capsule_sync::save_on(
                        *conn, *bundle.capsule);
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
                    co_await cnetboot::framework::outbox::mysql_outbox_store::append_on(
                        *conn, ev);
                if (!saved_outbox)
                    co_return std::unexpected{saved_outbox.error()};
            }

            co_return true;
        }, bundle.outcome.get());
}

auto billing_mapper::load_snapshot()
    -> cnetmod::task<std::expected<billing_snapshot, std::string>>
{
    billing_snapshot snap;

    // Bounded active working set: only open / partially_refunded invoices.
    cnetmod::orm::query_wrapper<billing_invoice_record> inv_q;
    inv_q.in(&billing_invoice_record::status,
             std::vector<std::string>{"open", "partially_refunded"})
        .order_by_desc(&billing_invoice_record::created_at_ms)
        .limit(10000);
    const auto invs = co_await invoices_.list(inv_q);
    if (!invs.ok())
        co_return std::unexpected{invs.error_msg};
    snap.invoices.reserve(invs.data.size());
    for (const auto& r : invs.data)
    {
        snap.invoices.push_back(invoice_record{
            .invoice_id = r.invoice_id,
            .tenant_id = r.tenant_id,
            .subscription_id = r.subscription_id,
            .plan_id = r.plan_id,
            .status = parse_invoice_status(r.status),
            .amount = {.minor = r.amount_minor, .currency = r.currency},
            .captured_minor = r.captured_minor,
            .refunded_minor = r.refunded_minor,
            .pending_refund_minor = r.pending_refund_minor,
            .rail_name = r.rail_name,
            .external_payment_id = r.external_payment_id,
            .idempotency_key = r.idempotency_key,
        });
    }

    // Bounded active subscriptions only.
    cnetmod::orm::query_wrapper<billing_subscription_record> sub_q;
    sub_q.in(&billing_subscription_record::status,
             std::vector<std::string>{"trialing", "active", "past_due"})
        .order_by_desc(&billing_subscription_record::updated_at_ms)
        .limit(10000);
    const auto subs = co_await subscriptions_.list(sub_q);
    if (!subs.ok())
        co_return std::unexpected{subs.error_msg};
    snap.subscriptions.reserve(subs.data.size());
    for (const auto& r : subs.data)
    {
        snap.subscriptions.push_back(subscription_record{
            .subscription_id = r.subscription_id,
            .tenant_id = r.tenant_id,
            .plan_id = r.plan_id,
            .status = parse_subscription_status(r.status),
            .rail_name = r.rail_name,
            .current_period_start_ms = r.current_period_start_ms,
            .current_period_end_ms = r.current_period_end_ms,
            .cancel_at_period_end = r.cancel_at_period_end != 0,
        });
    }

    // Bounded pending refunds only.
    cnetmod::orm::query_wrapper<billing_refund_record> ref_q;
    ref_q.eq(&billing_refund_record::status, std::string{"pending"})
        .order_by_desc(&billing_refund_record::created_at_ms)
        .limit(10000);
    const auto refs = co_await refunds_.list(ref_q);
    if (!refs.ok())
        co_return std::unexpected{refs.error_msg};
    snap.refunds.reserve(refs.data.size());
    for (const auto& r : refs.data)
        snap.refunds.push_back(to_refund(r));

    // Bounded recent hot L1 dedup cache (DB primary key remains authoritative for all history).
    cnetmod::orm::query_wrapper<billing_payment_fact_record> fact_q;
    fact_q.order_by_desc(&billing_payment_fact_record::processed_at_ms).limit(2048);
    const auto facts = co_await payment_facts_.list(fact_q);
    if (!facts.ok())
        co_return std::unexpected{facts.error_msg};
    snap.processed_facts.reserve(facts.data.size());
    for (const auto& r : facts.data)
        snap.processed_facts.emplace_back(r.rail_name, r.provider_event_id);

    co_return snap;
}

auto billing_mapper::checkout_invoice_id(std::string_view tenant, std::string_view key)
    -> cnetmod::task<std::expected<std::optional<std::string>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_invoice_record> q;
    q.eq(&billing_invoice_record::tenant_id, std::string{tenant})
        .eq(&billing_invoice_record::idempotency_key, std::string{key}).limit(1);
    const auto rows = co_await invoices_.list(q);
    if (!rows.ok()) co_return std::unexpected{rows.error_msg};
    if (rows.data.empty()) co_return std::optional<std::string>{};
    co_return std::optional<std::string>{rows.data.front().invoice_id};
}

auto billing_mapper::find_invoice(std::string_view invoice_id)
    -> cnetmod::task<std::expected<std::optional<invoice_record>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_invoice_record> q;
    q.eq(&billing_invoice_record::invoice_id, std::string{invoice_id}).limit(1);
    const auto res = co_await invoices_.list(q);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.data.empty())
        co_return std::optional<invoice_record>{std::nullopt};
    const auto& r = res.data.front();
    co_return std::optional<invoice_record>{invoice_record{
        .invoice_id = r.invoice_id,
        .tenant_id = r.tenant_id,
        .subscription_id = r.subscription_id,
        .plan_id = r.plan_id,
        .status = parse_invoice_status(r.status),
        .amount = {.minor = r.amount_minor, .currency = r.currency},
        .captured_minor = r.captured_minor,
        .refunded_minor = r.refunded_minor,
        .pending_refund_minor = r.pending_refund_minor,
        .rail_name = r.rail_name,
        .external_payment_id = r.external_payment_id,
        .idempotency_key = r.idempotency_key,
    }};
}

auto billing_mapper::find_subscription(std::string_view subscription_id)
    -> cnetmod::task<std::expected<std::optional<subscription_record>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_subscription_record> q;
    q.eq(&billing_subscription_record::subscription_id, std::string{subscription_id}).limit(1);
    const auto res = co_await subscriptions_.list(q);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.data.empty())
        co_return std::optional<subscription_record>{std::nullopt};
    const auto& r = res.data.front();
    co_return std::optional<subscription_record>{subscription_record{
        .subscription_id = r.subscription_id,
        .tenant_id = r.tenant_id,
        .plan_id = r.plan_id,
        .status = parse_subscription_status(r.status),
        .rail_name = r.rail_name,
        .current_period_start_ms = r.current_period_start_ms,
        .current_period_end_ms = r.current_period_end_ms,
        .cancel_at_period_end = r.cancel_at_period_end != 0,
    }};
}

auto billing_mapper::find_refund(std::string_view refund_id)
    -> cnetmod::task<std::expected<std::optional<refund_record>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_refund_record> q;
    q.eq(&billing_refund_record::refund_id, std::string{refund_id}).limit(1);
    const auto res = co_await refunds_.list(q);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    if (res.data.empty())
        co_return std::optional<refund_record>{std::nullopt};
    co_return std::optional{to_refund(res.data.front())};
}

} // namespace cnetboot::billing
