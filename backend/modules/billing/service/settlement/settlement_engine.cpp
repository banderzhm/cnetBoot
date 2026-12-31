module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetboot.framework.concurrency.distributed_lock;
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
namespace concurrency = cnetboot::framework::concurrency;
namespace saas = cnetboot::framework::saas;
using cnetboot::framework::now_ms;

} // namespace

billing_engine::billing_engine(
    payment_rail_registry& rails,
    saas::tenant_capsule_store* capsules,
    gas_credit_fn gas_creditor,
    saas::event_spine* events,
    std::shared_ptr<concurrency::distributed_lock_manager> locks)
    : locks_{
          locks ? std::move(locks)
                : std::make_shared<concurrency::distributed_lock_manager>(
                      std::make_shared<concurrency::in_memory_lock_store>())
      },
      rails_{&rails},
      capsules_{capsules},
      gas_creditor_{std::move(gas_creditor)},
      events_{events}
{}

void billing_engine::set_persistence_sink(settlement_mapper sink)
{
    if (sink.commit_atomic &&
        (sink.transaction || sink.save_invoice || sink.save_subscription || sink.save_refund ||
            sink.append_journal || sink.save_capsule || sink.record_payment_fact || sink.append_outbox))
        throw std::invalid_argument{
            "atomic settlement cannot be combined with row writers or an outer transaction"
        };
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
    auto current = std::atomic_load(&plans_);
    do
    {
        auto next = std::make_shared<plan_table>(*current);
        next->insert_or_assign(plan.plan_id, plan);
        if (std::atomic_compare_exchange_weak(
                &plans_,
                &current,
                std::shared_ptr<const plan_table>{std::move(next)}))
            return;
    } while (true);
}

auto billing_engine::ingest_webhook(
    std::string_view name,
    const header_table& headers,
    std::string_view body) -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    const auto rail = rails_->find(name);
    if (!rail)
        co_return std::unexpected{error_code::request_not_found};
    const auto fact = rail->verify_and_parse_webhook(headers, body);
    if (!fact)
        co_return std::unexpected{fact.error()};
    co_return co_await ingest_fact(*fact);
}

auto billing_engine::ingest_fact(const payment_fact& fact)
    -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    if (fact.rail_name.empty() || fact.provider_event_id.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    {
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        if (processed_facts_.contains({fact.rail_name, fact.provider_event_id}))
            co_return settlement_outcome{.deduplicated = true};
    }

    // Provider notifications may carry only the merchant refund identifier.
    if (fact.invoice_id.empty() && !fact.refund_id.empty() && fact.is_refund())
    {
        auto resolved = fact;
        if (sink_.load_refund)
        {
            auto row = co_await sink_.load_refund(fact.refund_id);
            if (!row)
                co_return std::unexpected{error_code::upstream_unavailable};
            if (*row)
                resolved.invoice_id = (**row).invoice_id;
        }
        else
        {
            co_await state_.lock_shared();
            cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
            auto it = refunds_.find(fact.refund_id);
            if (it != refunds_.end())
                resolved.invoice_id = it->second.invoice_id;
        }
        if (resolved.invoice_id.empty())
            co_return std::unexpected{error_code::request_not_found};
        co_return co_await ingest_fact(resolved);
    }

    // Invoice IDs are global primary keys shared by webhooks and tenant requests.
    auto key = fact.kind == payment_fact_kind::subscription_canceled
        ? "billing:subscription:" + fact.subscription_id
        : "billing:invoice:" + fact.invoice_id;
    auto work = [&](std::stop_token stop) {
        return settle_locked(fact, stop);
    };
    co_return co_await locks_->execute<settlement_outcome>(std::move(key), work);
}

auto billing_engine::settle_locked(const payment_fact& fact, std::stop_token stop, bool local_receipt)
    -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    const bool cancel = fact.kind == payment_fact_kind::subscription_canceled;
    const bool refunding = fact.is_refund();
    std::optional<invoice_record> invoice;
    std::optional<refund_record> refund;
    std::optional<subscription_record> subscription;
    std::optional<plan_definition> product;
    // Load authoritative rows after acquisition. Never overwrite a newer cache
    // entry with a suspended read. Only committed transitions publish changes.
    // Immediate receipts already own a pinned reservation under this lease.
    const bool read_invoice = !local_receipt && sink_.load_invoice;
    const bool read_refund = !local_receipt && sink_.load_refund;
    const bool read_subscription = sink_.load_subscription && (!local_receipt || sink_.reserve_refund);
    if (!cancel && read_invoice && !fact.invoice_id.empty())
    {
        auto row = co_await sink_.load_invoice(fact.invoice_id);
        if (!row)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (!*row)
            co_return std::unexpected{error_code::request_not_found};
        invoice = std::move(*row);
    }
    if (refunding && read_refund && !fact.refund_id.empty())
    {
        auto row = co_await sink_.load_refund(fact.refund_id);
        if (!row)
            co_return std::unexpected{error_code::upstream_unavailable};
        refund = std::move(*row);
    }
    {
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        if (processed_facts_.contains({fact.rail_name, fact.provider_event_id}))
            co_return settlement_outcome{.deduplicated = true};
        auto copy = [](const auto& rows, const auto& id, auto& dest) {
            if (auto it = rows.find(id); it != rows.end())
                dest = it->second;
        };
        if (!cancel && !read_invoice)
            copy(invoices_, fact.invoice_id, invoice);
        if (refunding && !read_refund)
            copy(refunds_, fact.refund_id, refund);
        if (invoice)
            copy(*std::atomic_load(&plans_), invoice->plan_id, product);
        if (!read_subscription && (cancel || invoice))
            copy(subscriptions_, cancel ? fact.subscription_id : invoice->subscription_id, subscription);
    }
    // A peer may already have closed a locally open invoice. Advance only
    // that projection so the reconciler stops polling it. Never regress a
    // settled row if this read was delayed behind another local commit.
    if (read_invoice && invoice && invoice->status != invoice_status::open)
    {
        co_await state_.lock();
        cache_write access{*this};
        auto it = invoices_.find(invoice->invoice_id);
        if (it != invoices_.end() && it->second.status == invoice_status::open &&
            it->second.tenant_id == invoice->tenant_id)
            it->second = *invoice;
    }
    if (refund &&
        (refund->invoice_id != fact.invoice_id || refund->rail_name != fact.rail_name ||
            (invoice && refund->tenant_id != invoice->tenant_id)))
        co_return std::unexpected{error_code::request_idempotency_conflict};
    if (read_subscription && (cancel || invoice))
    {
        const auto& id = cancel ? fact.subscription_id : invoice->subscription_id;
        if (!id.empty())
        {
            auto row = co_await sink_.load_subscription(id);
            if (!row)
                co_return std::unexpected{error_code::upstream_unavailable};
            subscription = std::move(*row);
        }
    }

    settlement_view view{
        .invoice = invoice ? &*invoice : nullptr,
        .subscription = subscription ? &*subscription : nullptr,
        .refund = refund ? &*refund : nullptr,
        .product = product ? &*product : nullptr,
        .manage_capsule = capsules_ != nullptr
    };
    if (invoice && capsules_)
        if (const auto previous = capsules_->find(invoice->tenant_id))
            view.capsule_version = previous->version;
    auto plan = plan_settlement(fact, view, fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms());
    if (!plan)
        co_return std::unexpected{plan.error()};
    if (plan->skip)
        co_return settlement_outcome{.deduplicated = false, .applied = false};
    if (stop.stop_requested())
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return co_await commit_transition(fact, *plan);
}

} // namespace cnetboot::billing
