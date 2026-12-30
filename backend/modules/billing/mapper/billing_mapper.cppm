/**
 * @brief ORM-backed persistence mapper for V009 billing entities with startup
 *        hydration and durable payment-fact deduplication.
 */
export module cnetboot.billing.mapper;

import std;
import cnetboot.framework.error;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;

export namespace cnetboot::billing {

class billing_mapper
{
public:
    billing_mapper(
        cnetmod::application::managed_repository<billing_invoice_record> invoices,
        cnetmod::application::managed_repository<billing_subscription_record> subscriptions,
        cnetmod::application::managed_repository<billing_refund_record> refunds,
        cnetmod::application::managed_repository<billing_journal_record> journals,
        cnetmod::application::managed_repository<billing_payment_fact_record> payment_facts) noexcept;

    [[nodiscard]] auto lookup_checkout(cnetmod::application::mysql_service& mysql,
        std::string_view tenant, std::string_view key, std::string_view return_url)
        -> cnetmod::task<std::expected<std::optional<checkout_result>, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto begin_checkout(cnetmod::application::mysql_service& mysql,
        const invoice_record& inv, std::string_view return_url, bool replay)
        -> cnetmod::task<std::expected<std::optional<checkout_session>, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto reserve_refund(cnetmod::application::mysql_service& mysql,
        const refund_record& ref, const invoice_record& inv)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto attach_receipt(cnetmod::application::mysql_service& mysql, const refund_record& ref)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto refund_by_key(std::string_view tenant, std::string_view key)
        -> cnetmod::task<std::expected<std::optional<refund_record>, std::string>>;

    [[nodiscard]] auto commit_checkout_tx(cnetmod::application::mysql_service& mysql,
        const invoice_record& inv, const subscription_record& sub, const checkout_session& session)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto save_invoice(const invoice_record& inv)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto save_subscription(const subscription_record& sub)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto save_refund(const refund_record& ref)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto append_journal(const journal_entry& entry)
        -> cnetmod::task<std::expected<void, std::string>>;

    /// Durable deduplication insert into billing_payment_fact_dedup.
    /// Returns true if newly recorded, false if already processed.
    [[nodiscard]] auto record_payment_fact(const payment_fact& fact)
        -> cnetmod::task<std::expected<bool, std::string>>;

    /// Single-connection atomic MySQL transaction committing payment fact dedup,
    /// invoice, subscription, refund, ledger journal, tenant capsule, and outbox
    /// together via unit_of_work + mysql_transaction_backend.
    /// Returns true if newly committed, false if already deduplicated in DB.
    [[nodiscard]] auto commit_settlement_tx(
        cnetmod::application::mysql_service& mysql,
        const settlement_commit_bundle& bundle)
        -> cnetmod::task<std::expected<bool, std::string>>;

    /// Load bounded active billing working set from MySQL for cold-start hydration.
    [[nodiscard]] auto load_snapshot()
        -> cnetmod::task<std::expected<billing_snapshot, std::string>>;

    /// Cache-aside point lookups for historical records outside the bounded startup snapshot.
    [[nodiscard]] auto checkout_invoice_id(std::string_view tenant, std::string_view key)
        -> cnetmod::task<std::expected<std::optional<std::string>, std::string>>;

    [[nodiscard]] auto find_invoice(std::string_view invoice_id)
        -> cnetmod::task<std::expected<std::optional<invoice_record>, std::string>>;

    [[nodiscard]] auto find_subscription(std::string_view subscription_id)
        -> cnetmod::task<std::expected<std::optional<subscription_record>, std::string>>;

    [[nodiscard]] auto find_refund(std::string_view refund_id)
        -> cnetmod::task<std::expected<std::optional<refund_record>, std::string>>;

private:
    cnetmod::application::managed_repository<billing_invoice_record> invoices_;
    cnetmod::application::managed_repository<billing_subscription_record> subscriptions_;
    cnetmod::application::managed_repository<billing_refund_record> refunds_;
    cnetmod::application::managed_repository<billing_journal_record> journals_;
    cnetmod::application::managed_repository<billing_payment_fact_record> payment_facts_;
};

/// Backward-compatible alias during repository -> mapper migration.
using mysql_billing_repository = billing_mapper;

} // namespace cnetboot::billing
