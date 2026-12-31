module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetboot.framework.concurrency.distributed_lock;
import cnetmod.security.jwt;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
using cnetboot::framework::now_ms;

} // namespace

auto billing_engine::request_refund(
    const saas::tenant_scope& scope,
    std::string_view invoice_id,
    std::int64_t amount_minor,
    std::string reason,
    clawback_policy clawback,
    std::string idempotency_key) -> cnetmod::task<std::expected<refund_record, error_code>>
{
    if (amount_minor <= 0 || idempotency_key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    auto work = [&](std::stop_token stop) {
        return refund_locked(
            scope,
            invoice_id,
            amount_minor,
            std::move(reason),
            clawback,
            std::move(idempotency_key),
            stop);
    };
    co_return co_await locks_->execute<refund_record>("billing:invoice:" + std::string{invoice_id}, work);
}

auto billing_engine::refund_locked(
    const saas::tenant_scope& scope,
    std::string_view invoice_id,
    std::int64_t amount_minor,
    std::string reason,
    clawback_policy clawback,
    std::string idempotency_key,
    std::stop_token stop) -> cnetmod::task<std::expected<refund_record, error_code>>
{
    struct invoice_pin
    {
        std::atomic_size_t* count{};
        ~invoice_pin()
        {
            if (count)
                --*count;
        }
    } pending_pin;
    if (sink_.commit_atomic)
    {
        co_await state_.lock();
        cache_write access{*this};
        pending_pin.count = &pinned_[std::string{invoice_id}];
        ++*pending_pin.count;
    }
    refund_record refund;
    invoice_record updated_invoice;
    std::string external_payment_id;
    std::string rail_name;
    const auto idem_key = std::pair{std::string{scope.tenant_id()}, idempotency_key};

    auto replay = [&](const refund_record& previous) -> std::expected<refund_record, error_code> {
        if (previous.invoice_id != invoice_id || previous.amount.minor != amount_minor ||
            previous.reason != reason || previous.clawback != clawback)
            return std::unexpected{error_code::request_idempotency_conflict};
        if (previous.status == refund_status::failed)
            return std::unexpected{error_code::upstream_unavailable};
        if (previous.status == refund_status::pending && previous.external_refund_id.empty())
            return std::unexpected{error_code::system_commit_unknown};
        return previous;
    };
    if (sink_.refund_by_key)
    {
        auto previous = co_await sink_.refund_by_key(idem_key.first, idem_key.second);
        if (!previous)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (*previous)
            co_return replay(**previous);
    }
    std::optional<invoice_record> current;
    if (sink_.reserve_refund && sink_.load_invoice)
    {
        auto row = co_await sink_.load_invoice(invoice_id);
        if (!row)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (!*row)
            co_return std::unexpected{error_code::request_not_found};
        current = std::move(*row);
    }
    else if (const auto loaded = co_await hydrate_invoice(invoice_id); !loaded)
        co_return std::unexpected{loaded.error()};
    if (stop.stop_requested())
        co_return std::unexpected{error_code::upstream_unavailable};
    {
        std::optional<cache_write> access;
        if (!current || !sink_.refund_by_key)
        {
            co_await state_.lock();
            access.emplace(*this);
        }
        if (!sink_.refund_by_key)
        {
            if (const auto it = refund_idem_.find(idem_key); it != refund_idem_.end())
                co_return replay(refunds_.at(it->second));
        }

        if (!current)
        {
            auto it = invoices_.find(invoice_id);
            if (it == invoices_.end())
                co_return std::unexpected{error_code::request_not_found};
            current = it->second;
        }

        // The durable path uses one fresh snapshot without warming unrelated
        // cache entries. Publish only after the reservation commits.
        auto inv = std::move(*current);
        if (!scope.is_system_admin() && inv.tenant_id != scope.tenant_id())
            co_return std::unexpected{error_code::request_not_found};
        if (inv.status != invoice_status::paid && inv.status != invoice_status::partially_refunded)
            co_return std::unexpected{error_code::request_invalid_argument};

        // Local fast rejection. The transactional store owns the final decision.
        if (!rails_->find(inv.rail_name))
            co_return std::unexpected{error_code::upstream_unavailable};
        if (sink_.reserve_refund && inv.pending_refund_minor != 0)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        if (amount_minor > inv.refundable_minor())
            co_return std::unexpected{error_code::request_idempotency_conflict};

        const auto id = cnetmod::security::generate_secure_token(16);
        inv.pending_refund_minor += amount_minor;
        updated_invoice = inv;
        refund = refund_record{
            .refund_id = "ref-" + id,
            .invoice_id = inv.invoice_id,
            .tenant_id = inv.tenant_id,
            .status = refund_status::pending,
            .amount = {.minor = amount_minor, .currency = inv.amount.currency},
            .rail_name = inv.rail_name,
            .reason = std::move(reason),
            .clawback = clawback,
            .idempotency_key = idempotency_key,
        };
        external_payment_id = inv.external_payment_id;
        rail_name = inv.rail_name;
        if (!sink_.reserve_refund)
        {
            invoices_.at(inv.invoice_id) = updated_invoice;
            refunds_.emplace(refund.refund_id, refund);
            refund_idem_.emplace(idem_key, refund.refund_id);
        }
    }

    const auto rail = rails_->find(rail_name);
    if (!rail)
        co_return std::unexpected{error_code::upstream_unavailable};

    if (sink_.reserve_refund)
    {
        auto reserved = co_await sink_.reserve_refund(refund, updated_invoice);
        if (!reserved)
            co_return std::unexpected{reserved.error()};
        co_await state_.lock();
        cache_write access{*this};
        invoices_.insert_or_assign(updated_invoice.invoice_id, updated_invoice);
        refunds_.emplace(refund.refund_id, refund);
        refund_idem_.emplace(idem_key, refund.refund_id);
    }
    if (stop.stop_requested())
        co_return std::unexpected{error_code::system_commit_unknown};
    auto receipt = co_await rail->create_refund(
        refund_command{
            .refund_id = refund.refund_id,
            .invoice_id = refund.invoice_id,
            .external_payment_id = external_payment_id,
            .amount = refund.amount,
            .reason = refund.reason,
            .idempotency_key = refund.idempotency_key,
        });

    if (stop.stop_requested())
        co_return std::unexpected{error_code::system_commit_unknown};
    if (!receipt)
    {
        // A gateway transport error cannot prove that the transfer failed.
        // Retain the durable reservation until a confirmed outcome arrives.
        if (sink_.reserve_refund)
            co_return std::unexpected{error_code::system_commit_unknown};
        co_await state_.lock();
        cache_write access{*this};
        invoices_.at(refund.invoice_id).pending_refund_minor -= refund.amount.minor;
        refunds_.at(refund.refund_id).status = refund_status::failed;
        co_return std::unexpected{error_code::upstream_unavailable};
    }

    refund.external_refund_id = receipt->external_refund_id;
    {
        co_await state_.lock();
        cache_write access{*this};
        refunds_.at(refund.refund_id).external_refund_id = receipt->external_refund_id;
    }

    if (sink_.attach_receipt)
    {
        if (!(co_await sink_.attach_receipt(refund)))
            co_return std::unexpected{error_code::system_commit_unknown};
    }
    else if (sink_.save_refund)
    {
        const auto saved_ref = co_await sink_.save_refund(refund);
        if (!saved_ref)
            co_return std::unexpected{error_code::upstream_unavailable};
    }
    if (!sink_.reserve_refund && sink_.save_invoice)
    {
        const auto saved_inv = co_await sink_.save_invoice(updated_invoice);
        if (!saved_inv)
            co_return std::unexpected{error_code::upstream_unavailable};
    }

    if (receipt->settled_immediately)
    {
        const auto settled = co_await settle_locked(
            payment_fact{
                .rail_name = refund.rail_name,
                .provider_event_id = std::format("sync_refund_{}", refund.refund_id),
                .kind = payment_fact_kind::refund_succeeded,
                .invoice_id = refund.invoice_id,
                .refund_id = refund.refund_id,
                .external_refund_id = receipt->external_refund_id,
                .amount = refund.amount,
                .occurred_at_ms = now_ms(),
            },
            stop,
            true);
        if (!settled)
            co_return std::unexpected{settled.error()};
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        refund = refunds_.at(refund.refund_id);
    }

    co_return refund;
}

} // namespace cnetboot::billing
