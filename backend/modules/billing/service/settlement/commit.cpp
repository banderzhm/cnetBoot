module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.time;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace outbox = cnetboot::framework::outbox;
namespace saas = cnetboot::framework::saas;
namespace tx = cnetboot::framework::transaction;
using cnetboot::framework::now_ms;

} // namespace

auto billing_engine::commit_transition(const payment_fact& fact, planned_transition& plan)
    -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    const auto dedup_key = std::pair{fact.rail_name, fact.provider_event_id};
    auto make_outbox = [&] {
        return outbox::outbox_event{
            .tenant_id = plan.tenant_id.empty() ? std::string{"default"} : plan.tenant_id,
            .aggregate_type = plan.event->aggregate_type,
            .aggregate_id = plan.event->aggregate_id,
            .event_type = plan.event->event_type,
            .payload_json = plan.event->payload_json,
            .event_key = plan.event->event_id,
            .next_attempt_at_ms = now_ms(),
        };
    };
    // Phase 2: Durable transactional write FIRST (DB is authoritative; zero swallowed errors).
    bool db_deduplicated = false;
    auto durable = std::make_shared<tx::transaction_report>();
    auto run_durable_writes = [&]() -> cnetmod::task<std::expected<void, std::string>> {
        if (sink_.commit_atomic)
        {
            settlement_commit_bundle bundle{
                .fact = fact,
                .applied = plan.applied,
                .invoice = plan.invoice,
                .subscription = plan.subscription,
                .refund = plan.refund,
                .journal = plan.journal,
                .capsule = plan.capsule,
                .outcome = durable,
            };
            if (plan.event)
                bundle.outbox = make_outbox();
            const auto atomic_res = co_await sink_.commit_atomic(bundle);
            if (!atomic_res)
                co_return std::unexpected{atomic_res.error()};
            if (!*atomic_res)
                db_deduplicated = true;
            co_return {};
        }

        if (sink_.record_payment_fact)
        {
            const auto recorded = co_await sink_.record_payment_fact(fact);
            if (!recorded)
                co_return std::unexpected{recorded.error()};
            if (!*recorded)
            {
                db_deduplicated = true;
                co_return {};
            }
        }
        if (!plan.applied)
            co_return {};

        if (plan.invoice && sink_.save_invoice)
        {
            const auto r = co_await sink_.save_invoice(*plan.invoice);
            if (!r)
                co_return std::unexpected{r.error()};
        }
        if (plan.subscription && sink_.save_subscription)
        {
            const auto r = co_await sink_.save_subscription(*plan.subscription);
            if (!r)
                co_return std::unexpected{r.error()};
        }
        if (plan.refund && sink_.save_refund)
        {
            const auto r = co_await sink_.save_refund(*plan.refund);
            if (!r)
                co_return std::unexpected{r.error()};
        }
        if (plan.journal && sink_.append_journal)
        {
            const auto r = co_await sink_.append_journal(*plan.journal);
            if (!r)
                co_return std::unexpected{r.error()};
        }
        if (plan.capsule && sink_.save_capsule)
        {
            const auto r = co_await sink_.save_capsule(*plan.capsule);
            if (!r)
                co_return std::unexpected{r.error()};
        }
        if (plan.event && sink_.append_outbox)
        {
            const auto r = co_await sink_.append_outbox(make_outbox());
            if (!r)
                co_return std::unexpected{r.error()};
        }
        co_return {};
    };

    auto commit_in_memory = [&]() -> cnetmod::task<void> {
        {
            co_await state_.lock();
            cache_write access{*this};
            processed_facts_.insert(dedup_key);
            if (!plan.applied)
                co_return;
            if (plan.invoice)
                invoices_.insert_or_assign(plan.invoice->invoice_id, *plan.invoice);
            if (plan.subscription)
                subscriptions_.insert_or_assign(plan.subscription->subscription_id, *plan.subscription);
            if (plan.refund)
                refunds_.insert_or_assign(plan.refund->refund_id, *plan.refund);
            if (plan.journal)
            {
                (void)ledger_.post(
                    plan.journal->tenant_id,
                    plan.journal->debit_account,
                    plan.journal->credit_account,
                    plan.journal->amount,
                    plan.journal->reference);
            }
        }
        if (plan.capsule && capsules_ != nullptr)
            capsules_->put(*plan.capsule);
        if (plan.gas_credit > 0 && gas_creditor_)
            gas_creditor_(plan.tenant_id, plan.gas_credit);
        if (plan.gas_clawback > 0 && gas_clawback_)
            gas_clawback_(plan.tenant_id, plan.gas_clawback);
    };

    auto publish_event = [&]() -> cnetmod::task<void> {
        if (plan.event && events_ != nullptr && capsules_ != nullptr)
        {
            plan.event->outbox_committed = sink_.commit_atomic || sink_.append_outbox;
            if (const auto scope = saas::tenant_scope_issuer::issue_from_store(*capsules_, plan.tenant_id))
                (void)co_await events_->publish(*scope, std::move(*plan.event));
        }
    };

    if (sink_.transaction != nullptr)
    {
        tx::unit_of_work uow{*sink_.transaction};
        tx::transaction_report outer;
        const auto tx_res = co_await uow.execute<void>(
            [&](tx::transaction_scope& scope) -> cnetmod::task<std::expected<void, std::string>> {
                const auto wrote = co_await run_durable_writes();
                if (!wrote)
                    co_return std::unexpected{wrote.error()};
                if (!db_deduplicated)
                {
                    scope.after_commit([&]() -> cnetmod::task<void> {
                        co_await commit_in_memory();
                        co_await publish_event();
                    });
                }
                co_return {};
            },
            &outer);
        if (outer.state == tx::transaction_state::commit_unknown ||
            durable->state == tx::transaction_state::commit_unknown)
            co_return std::unexpected{error_code::system_commit_unknown};
        if (!tx_res)
            co_return std::unexpected{error_code::upstream_unavailable};
    }
    else
    {
        const auto wrote = co_await run_durable_writes();
        if (durable->state == tx::transaction_state::commit_unknown)
            co_return std::unexpected{error_code::system_commit_unknown};
        if (!wrote)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (!db_deduplicated)
        {
            co_await commit_in_memory();
            co_await publish_event();
        }
    }

    if (db_deduplicated)
    {
        co_await state_.lock();
        cache_write access{*this};
        processed_facts_.insert(dedup_key);
        co_return settlement_outcome{.deduplicated = true, .applied = false};
    }

    co_return settlement_outcome{.deduplicated = false, .applied = plan.applied};
}

} // namespace cnetboot::billing
