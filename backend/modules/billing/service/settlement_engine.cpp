module cnetboot.billing.service.settlement_engine;

import std;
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

billing_engine::billing_engine(payment_rail_registry& rails,
    saas::tenant_capsule_store* capsules, gas_credit_fn gas_creditor,
    saas::event_spine* events) noexcept
    : rails_{&rails},
      capsules_{capsules},
      gas_creditor_{std::move(gas_creditor)},
      events_{events}
{
}

void billing_engine::set_persistence_sink(settlement_persistence_sink sink)
{
    if (sink.commit_atomic && (sink.transaction || sink.save_invoice || sink.save_subscription ||
        sink.save_refund || sink.append_journal || sink.save_capsule || sink.record_payment_fact ||
        sink.append_outbox))
        throw std::invalid_argument{"atomic settlement cannot be combined with row writers or an outer transaction"};
    sink_ = std::move(sink);
}

void billing_engine::set_gas_clawback(gas_credit_fn clawback) noexcept
{
    gas_clawback_ = std::move(clawback);
}

void billing_engine::register_plan(plan_definition plan)
{
    if (plan.plan_id.empty())
        return;
    std::unique_lock lock{mutex_};
    plans_[plan.plan_id] = std::move(plan);
}

auto billing_engine::ingest_fact(const payment_fact& fact)
    -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    if (fact.rail_name.empty() || fact.provider_event_id.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    invoice_pin pending_pin{*this, fact.invoice_id};
    const auto dedup_key = std::pair{fact.rail_name, fact.provider_event_id};

    // Avoid hydrating historical records for events already applied on this node.
    // Keep the second check after any suspended loads.
    {
        std::shared_lock lock{mutex_};
        if (processed_facts_.contains(dedup_key))
            co_return settlement_outcome{.deduplicated = true, .applied = false};
    }

    // Cache-aside DB hydration before Phase 1 so bounded startup snapshots never
    // lose historical paid invoices or subscriptions on refund/dispute webhooks.
    if (const auto loaded = co_await ensure_loaded(fact.invoice_id, fact.refund_id); !loaded)
        co_return std::unexpected{loaded.error()};

    // A different node may have reserved the refund after this invoice
    // entered our cache. Use the database balance for a remote callback,
    // leaving the immediate local receipt path free of extra reads.
    std::optional<invoice_record> reserved_invoice;
    if (sink_.reserve_refund && sink_.load_invoice &&
        (fact.kind == payment_fact_kind::refund_failed || fact.kind == payment_fact_kind::refund_succeeded))
    {
        bool refresh = false;
        {
            std::shared_lock lock{mutex_};
            auto ref = refunds_.find(fact.refund_id);
            auto inv = invoices_.find(fact.invoice_id);
            if (ref != refunds_.end() && ref->second.status == refund_status::pending)
            {
                if (ref->second.invoice_id != fact.invoice_id || ref->second.rail_name != fact.rail_name)
                    co_return std::unexpected{error_code::request_idempotency_conflict};
                refresh = inv == invoices_.end() || inv->second.pending_refund_minor != ref->second.amount.minor;
            }
        }
        if (refresh)
        {
            auto row = co_await sink_.load_invoice(fact.invoice_id);
            if (!row || !*row) co_return std::unexpected{error_code::upstream_unavailable};
            reserved_invoice = std::move(**row);
        }
    }

    planned_transition plan;
    {
        std::shared_lock lock{mutex_};
        if (processed_facts_.contains(dedup_key))
            co_return settlement_outcome{.deduplicated = true, .applied = false};
        auto lookup = [](const auto& rows, const std::string& key) {
            const auto it = rows.find(key);
            return it == rows.end() ? nullptr : &it->second;
        };
        settlement_view view;
        view.refund = lookup(refunds_, fact.refund_id);
        const auto& invoice_id = fact.kind == payment_fact_kind::refund_failed && view.refund
            ? view.refund->invoice_id : fact.invoice_id;
        view.invoice = lookup(invoices_, invoice_id);
        if (view.invoice && reserved_invoice && reserved_invoice->invoice_id == invoice_id)
            view.invoice = &*reserved_invoice;
        if (view.invoice)
        {
            view.product = lookup(plans_, view.invoice->plan_id);
            view.subscription = lookup(subscriptions_, view.invoice->subscription_id);
            view.manage_capsule = capsules_ != nullptr;
            if (capsules_)
                if (const auto previous = capsules_->find(view.invoice->tenant_id))
                    view.capsule_version = previous->version;
        }
        if (fact.kind == payment_fact_kind::subscription_canceled)
            view.subscription = lookup(subscriptions_, fact.subscription_id);
        auto result = plan_settlement(fact, view, fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms());
        if (!result) co_return std::unexpected{result.error()};
        if (result->skip) co_return settlement_outcome{.deduplicated = false, .applied = false};
        plan = std::move(*result);
    }
    co_return co_await commit_transition(fact, plan);
}

} // namespace cnetboot::billing
