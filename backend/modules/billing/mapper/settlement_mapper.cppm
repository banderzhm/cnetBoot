export module cnetboot.billing.mapper.settlement_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.domain.money_ledger;
export import cnetboot.billing.domain.settlement;

export namespace cnetboot::billing {

/**
 * @brief Atomic settlement write bundle committed inside a single database
 *        transaction (payment fact dedup + invoice/subscription/refund/journal
 *        + tenant capsule + transactional outbox).
 */
struct settlement_commit_bundle
{
    payment_fact fact;
    bool applied{false};
    std::optional<invoice_record> invoice;
    std::optional<subscription_record> subscription;
    std::optional<refund_record> refund;
    std::optional<journal_entry> journal;
    std::optional<cnetboot::framework::saas::tenant_capsule> capsule;
    std::optional<cnetboot::framework::outbox::outbox_event> outbox;
    std::shared_ptr<cnetboot::framework::transaction::transaction_report> outcome;
};

/**
 * @brief Async persistence sink executed inside a unit-of-work transaction boundary
 *        before in-memory caches are updated.
 */
struct settlement_mapper
{
    cnetboot::framework::transaction::transaction_backend* transaction{};
    std::function<cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>(
        const invoice_record&,
        const subscription_record&,
        const checkout_session&)>
        commit_checkout;
    std::function<cnetmod::task<
        std::expected<std::optional<checkout_session>, cnetboot::framework::error::error_code>>(
        const invoice_record&,
        std::string_view,
        bool)>
        begin_checkout;
    std::function<cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>(
        const refund_record&,
        const invoice_record&)>
        reserve_refund;
    std::function<cnetmod::task<std::expected<void, std::string>>(const refund_record&)> attach_receipt;
    std::function<cnetmod::task<std::expected<std::optional<refund_record>, std::string>>(
        std::string_view,
        std::string_view)>
        refund_by_key;

    /// Optional single-connection atomic DB transaction commit (preferred in production).
    /// Returns true if newly committed, false if already deduplicated in DB.
    std::function<cnetmod::task<std::expected<bool, std::string>>(const settlement_commit_bundle&)>
        commit_atomic;

    std::function<cnetmod::task<std::expected<void, std::string>>(const invoice_record&)> save_invoice;
    std::function<cnetmod::task<std::expected<void, std::string>>(const subscription_record&)>
        save_subscription;
    std::function<cnetmod::task<std::expected<void, std::string>>(const refund_record&)> save_refund;
    std::function<cnetmod::task<std::expected<void, std::string>>(const journal_entry&)> append_journal;
    std::function<cnetmod::task<std::expected<void, std::string>>(
        const cnetboot::framework::saas::tenant_capsule&)>
        save_capsule;
    /// Durable cross-instance fact deduplication: returns true if newly inserted, false if duplicate.
    std::function<cnetmod::task<std::expected<bool, std::string>>(const payment_fact&)> record_payment_fact;
    /// Durable transactional outbox append executed in the same transaction boundary.
    std::function<cnetmod::task<std::expected<std::int64_t, std::string>>(
        cnetboot::framework::outbox::outbox_event)>
        append_outbox;

    std::function<cnetmod::task<std::expected<std::optional<std::string>, std::string>>(
        std::string_view,
        std::string_view)>
        checkout_invoice_id;

    // Optional single-snapshot replay for database-backed checkouts.
    std::function<cnetmod::task<
        std::expected<std::optional<checkout_result>, cnetboot::framework::error::error_code>>(
        std::string_view,
        std::string_view,
        std::string_view)>
        lookup_checkout;

    /// Cache-aside DB fallback loaders used when bounded startup hydration does not
    /// contain a historical invoice (e.g. paid invoice refunded after restart).
    std::function<cnetmod::task<std::expected<std::optional<invoice_record>, std::string>>(
        std::string_view)>
        load_invoice;
    std::function<cnetmod::task<std::expected<std::optional<subscription_record>, std::string>>(
        std::string_view)>
        load_subscription;
    std::function<cnetmod::task<std::expected<std::optional<refund_record>, std::string>>(std::string_view)>
        load_refund;
};

} // namespace cnetboot::billing
