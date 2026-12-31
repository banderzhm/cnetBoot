module;

#include <cnetmod/orm.hpp>

module cnetboot.billing.mapper.billing_mapper;

import std;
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
struct checkout_snapshot_row
{
    std::string invoice_id;
    std::string tenant_id;
    std::string idempotency_key;
    std::string subscription_id;
    std::string plan_id;
    std::string invoice_status;
    std::int64_t amount_minor{};
    std::string currency;
    std::int64_t captured_minor{};
    std::int64_t refunded_minor{};
    std::int64_t pending_refund_minor{};
    std::string rail_name;
    std::string external_payment_id;
    std::string subscription_status;
    std::int64_t current_period_start_ms{};
    std::int64_t current_period_end_ms{};
    std::int64_t cancel_at_period_end{};
    std::string return_url;
    std::string checkout_url;
    std::string qr_code_url;
    std::int64_t complete{};
};

} // namespace cnetboot::billing

CNETMOD_PROJECTION(
    cnetboot::billing::checkout_snapshot_row,
    CNETMOD_FIELD(invoice_id, "invoice_id", varchar),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(idempotency_key, "idempotency_key", varchar),
    CNETMOD_FIELD(subscription_id, "subscription_id", varchar),
    CNETMOD_FIELD(plan_id, "plan_id", varchar),
    CNETMOD_FIELD(invoice_status, "invoice_status", varchar),
    CNETMOD_FIELD(amount_minor, "amount_minor", bigint),
    CNETMOD_FIELD(currency, "currency", varchar),
    CNETMOD_FIELD(captured_minor, "captured_minor", bigint),
    CNETMOD_FIELD(refunded_minor, "refunded_minor", bigint),
    CNETMOD_FIELD(pending_refund_minor, "pending_refund_minor", bigint),
    CNETMOD_FIELD(rail_name, "rail_name", varchar),
    CNETMOD_FIELD(external_payment_id, "external_payment_id", varchar),
    CNETMOD_FIELD(subscription_status, "subscription_status", varchar),
    CNETMOD_FIELD(current_period_start_ms, "current_period_start_ms", bigint),
    CNETMOD_FIELD(current_period_end_ms, "current_period_end_ms", bigint),
    CNETMOD_FIELD(cancel_at_period_end, "cancel_at_period_end", bigint),
    CNETMOD_FIELD(return_url, "return_url", varchar),
    CNETMOD_FIELD(checkout_url, "checkout_url", varchar),
    CNETMOD_FIELD(qr_code_url, "qr_code_url", varchar),
    CNETMOD_FIELD(complete, "complete", bigint))

namespace {
auto billing_read_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "BillingReadMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::billing {
using cnetboot::framework::now_ms;

namespace {
[[nodiscard]] auto parse_invoice_status(std::string_view s) noexcept -> invoice_status
{
    if (s == "paid")
        return invoice_status::paid;
    if (s == "partially_refunded")
        return invoice_status::partially_refunded;
    if (s == "refunded")
        return invoice_status::refunded;
    if (s == "voided")
        return invoice_status::voided;
    return invoice_status::open;
}

[[nodiscard]] auto parse_subscription_status(std::string_view s) noexcept -> subscription_status
{
    if (s == "active")
        return subscription_status::active;
    if (s == "past_due")
        return subscription_status::past_due;
    if (s == "canceled")
        return subscription_status::canceled;
    return subscription_status::trialing;
}

[[nodiscard]] auto parse_refund_status(std::string_view s) noexcept -> refund_status
{
    if (s == "succeeded")
        return refund_status::succeeded;
    if (s == "failed")
        return refund_status::failed;
    return refund_status::pending;
}

[[nodiscard]] auto parse_clawback_policy(std::string_view s) noexcept -> clawback_policy
{
    if (s == "period_end_downgrade")
        return clawback_policy::period_end_downgrade;
    if (s == "pro_rata_gas_only")
        return clawback_policy::pro_rata_gas_only;
    return clawback_policy::immediate_downgrade;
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

auto billing_mapper::lookup_checkout(
    cnetmod::application::mysql_service& mysql,
    std::string_view tenant,
    std::string_view key,
    std::string_view return_url)
    -> cnetmod::task<std::expected<std::optional<checkout_result>, cnetboot::framework::error::error_code>>
{
    using cnetboot::framework::error::error_code;
    auto conn = co_await mysql.acquire();
    if (!conn)
        co_return std::unexpected{error_code::upstream_unavailable};
    // Anchor on the invoice so a legacy invoice without a recorded session
    // cannot be mistaken for a fresh key. All three reads share one snapshot.
    cnetmod::orm::param_context checkout_args;
    checkout_args.set("tenantId", std::string{tenant});
    checkout_args.set("idempotencyKey", std::string{key});
    auto rows = co_await billing_read_sql().select<checkout_snapshot_row>(
        conn->get(),
        "BillingReadMapper.checkout",
        std::move(checkout_args));
    if (!rows)
        co_return std::unexpected{error_code::upstream_unavailable};
    if (rows->empty())
        co_return std::optional<checkout_result>{};
    const auto& r = rows->front();
    if (rows->size() != 1 || r.invoice_status != "open" || !r.complete || r.return_url != return_url)
        co_return std::unexpected{error_code::request_idempotency_conflict};
    checkout_result out;
    out.invoice = invoice_record{
        .invoice_id = r.invoice_id,
        .tenant_id = r.tenant_id,
        .subscription_id = r.subscription_id,
        .plan_id = r.plan_id,
        .status = invoice_status::open,
        .amount = {.minor = r.amount_minor, .currency = r.currency},
        .captured_minor = r.captured_minor,
        .refunded_minor = r.refunded_minor,
        .pending_refund_minor = r.pending_refund_minor,
        .rail_name = r.rail_name,
        .external_payment_id = r.external_payment_id,
        .idempotency_key = r.idempotency_key
    };
    out.subscription = subscription_record{
        .subscription_id = r.subscription_id,
        .tenant_id = r.tenant_id,
        .plan_id = r.plan_id,
        .status = parse_subscription_status(r.subscription_status),
        .rail_name = r.rail_name,
        .current_period_start_ms = r.current_period_start_ms,
        .current_period_end_ms = r.current_period_end_ms,
        .cancel_at_period_end = r.cancel_at_period_end != 0
    };
    out.session = checkout_session{
        .rail_name = r.rail_name,
        .external_payment_id = r.external_payment_id,
        .checkout_url = r.checkout_url,
        .qr_code_url = r.qr_code_url
    };
    co_return std::optional{std::move(out)};
}

auto billing_mapper::refund_by_key(std::string_view tenant, std::string_view key)
    -> cnetmod::task<std::expected<std::optional<refund_record>, std::string>>
{
    cnetmod::orm::query_wrapper<billing_refund_record> q;
    q.eq(&billing_refund_record::tenant_id, std::string{tenant})
        .eq(&billing_refund_record::idempotency_key, std::string{key})
        .limit(1);
    auto rows = co_await refunds_.list(q);
    if (!rows.ok())
        co_return std::unexpected{rows.error_msg};
    if (rows.data.empty())
        co_return std::optional<refund_record>{};
    co_return std::optional{to_refund(rows.data.front())};
}

auto billing_mapper::load_snapshot() -> cnetmod::task<std::expected<billing_snapshot, std::string>>
{
    billing_snapshot snap;

    // Bounded active working set: only open / partially_refunded invoices.
    cnetmod::orm::query_wrapper<billing_invoice_record> inv_q;
    inv_q.in(&billing_invoice_record::status, std::vector<std::string>{"open", "partially_refunded"})
        .order_by_desc(&billing_invoice_record::created_at_ms)
        .limit(10000);
    const auto invs = co_await invoices_.list(inv_q);
    if (!invs.ok())
        co_return std::unexpected{invs.error_msg};
    snap.invoices.reserve(invs.data.size());
    for (const auto& r : invs.data)
    {
        snap.invoices.push_back(
            invoice_record{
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
    sub_q
        .in(&billing_subscription_record::status,
            std::vector<std::string>{"trialing", "active", "past_due"})
        .order_by_desc(&billing_subscription_record::updated_at_ms)
        .limit(10000);
    const auto subs = co_await subscriptions_.list(sub_q);
    if (!subs.ok())
        co_return std::unexpected{subs.error_msg};
    snap.subscriptions.reserve(subs.data.size());
    for (const auto& r : subs.data)
    {
        snap.subscriptions.push_back(
            subscription_record{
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
        .eq(&billing_invoice_record::idempotency_key, std::string{key})
        .limit(1);
    const auto rows = co_await invoices_.list(q);
    if (!rows.ok())
        co_return std::unexpected{rows.error_msg};
    if (rows.data.empty())
        co_return std::optional<std::string>{};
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
