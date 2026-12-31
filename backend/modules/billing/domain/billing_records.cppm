module;

#include <cnetmod/orm.hpp>

export module cnetboot.billing.domain.billing_records;

import std;
import cnetmod.orm;

export namespace cnetboot::billing {

struct billing_invoice_record
{
    std::string invoice_id;
    std::string tenant_id;
    std::string subscription_id;
    std::string plan_id;
    std::string status{"open"};
    std::int64_t amount_minor{};
    std::int64_t captured_minor{};
    std::int64_t refunded_minor{};
    std::int64_t pending_refund_minor{};
    std::string currency{"CNY"};
    std::string rail_name;
    std::string external_payment_id;
    std::string idempotency_key;
    std::int64_t created_at_ms{};
    std::int64_t paid_at_ms{};
};

struct billing_subscription_record
{
    std::string subscription_id;
    std::string tenant_id;
    std::string plan_id;
    std::string status{"trialing"};
    std::string rail_name;
    std::string external_subscription_id;
    std::int64_t current_period_start_ms{};
    std::int64_t current_period_end_ms{};
    int cancel_at_period_end{};
    std::int64_t updated_at_ms{};
};

struct billing_refund_record
{
    std::string refund_id;
    std::string invoice_id;
    std::string tenant_id;
    std::string status{"pending"};
    std::int64_t amount_minor{};
    std::string currency{"CNY"};
    std::string rail_name;
    std::string external_refund_id;
    std::string reason;
    std::string clawback_policy{"immediate_downgrade"};
    std::string idempotency_key;
    std::int64_t created_at_ms{};
    std::int64_t settled_at_ms{};
};

struct billing_journal_record
{
    std::uint64_t id{};
    std::string journal_id;
    std::string tenant_id;
    std::string debit_account;
    std::string credit_account;
    std::int64_t amount_minor{};
    std::string currency{"CNY"};
    std::string reference;
    std::int64_t created_at_ms{};
};

struct billing_payment_fact_record
{
    std::string rail_name;
    std::string provider_event_id;
    std::string fact_kind;
    std::string invoice_id;
    std::int64_t processed_at_ms{};
};

} // namespace cnetboot::billing

CNETMOD_MODEL(
    cnetboot::billing::billing_invoice_record,
    "billing_invoice",
    CNETMOD_FIELD(invoice_id, "invoice_id", varchar, PK),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(subscription_id, "subscription_id", varchar),
    CNETMOD_FIELD(plan_id, "plan_id", varchar),
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(amount_minor, "amount_minor", bigint),
    CNETMOD_FIELD(captured_minor, "captured_minor", bigint),
    CNETMOD_FIELD(refunded_minor, "refunded_minor", bigint),
    CNETMOD_FIELD(pending_refund_minor, "pending_refund_minor", bigint),
    CNETMOD_FIELD(currency, "currency", varchar),
    CNETMOD_FIELD(rail_name, "rail_name", varchar),
    CNETMOD_FIELD(external_payment_id, "external_payment_id", varchar),
    CNETMOD_FIELD(idempotency_key, "idempotency_key", varchar),
    CNETMOD_FIELD(created_at_ms, "created_at_ms", bigint),
    CNETMOD_FIELD(paid_at_ms, "paid_at_ms", bigint))

CNETMOD_MODEL(
    cnetboot::billing::billing_subscription_record,
    "billing_subscription",
    CNETMOD_FIELD(subscription_id, "subscription_id", varchar, PK),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(plan_id, "plan_id", varchar),
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(rail_name, "rail_name", varchar),
    CNETMOD_FIELD(external_subscription_id, "external_subscription_id", varchar),
    CNETMOD_FIELD(current_period_start_ms, "current_period_start_ms", bigint),
    CNETMOD_FIELD(current_period_end_ms, "current_period_end_ms", bigint),
    CNETMOD_FIELD(cancel_at_period_end, "cancel_at_period_end", int_),
    CNETMOD_FIELD(updated_at_ms, "updated_at_ms", bigint))

CNETMOD_MODEL(
    cnetboot::billing::billing_refund_record,
    "billing_refund",
    CNETMOD_FIELD(refund_id, "refund_id", varchar, PK),
    CNETMOD_FIELD(invoice_id, "invoice_id", varchar),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(status, "status", varchar),
    CNETMOD_FIELD(amount_minor, "amount_minor", bigint),
    CNETMOD_FIELD(currency, "currency", varchar),
    CNETMOD_FIELD(rail_name, "rail_name", varchar),
    CNETMOD_FIELD(external_refund_id, "external_refund_id", varchar),
    CNETMOD_FIELD(reason, "reason", varchar),
    CNETMOD_FIELD(clawback_policy, "clawback_policy", varchar),
    CNETMOD_FIELD(idempotency_key, "idempotency_key", varchar),
    CNETMOD_FIELD(created_at_ms, "created_at_ms", bigint),
    CNETMOD_FIELD(settled_at_ms, "settled_at_ms", bigint))

CNETMOD_MODEL(
    cnetboot::billing::billing_journal_record,
    "billing_ledger_journal",
    CNETMOD_FIELD(id, "id", bigint, PK | AUTO_INC),
    CNETMOD_FIELD(journal_id, "journal_id", varchar),
    CNETMOD_FIELD(tenant_id, "tenant_id", varchar),
    CNETMOD_FIELD(debit_account, "debit_account", varchar),
    CNETMOD_FIELD(credit_account, "credit_account", varchar),
    CNETMOD_FIELD(amount_minor, "amount_minor", bigint),
    CNETMOD_FIELD(currency, "currency", varchar),
    CNETMOD_FIELD(reference, "reference", varchar),
    CNETMOD_FIELD(created_at_ms, "created_at_ms", bigint))

CNETMOD_MODEL(
    cnetboot::billing::billing_payment_fact_record,
    "billing_payment_fact_dedup",
    CNETMOD_FIELD(rail_name, "rail_name", varchar, PK),
    CNETMOD_FIELD(provider_event_id, "provider_event_id", varchar, PK),
    CNETMOD_FIELD(fact_kind, "fact_kind", varchar),
    CNETMOD_FIELD(invoice_id, "invoice_id", varchar),
    CNETMOD_FIELD(processed_at_ms, "processed_at_ms", bigint))
