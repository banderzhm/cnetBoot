module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.time;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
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

billing_engine::billing_engine(payment_rail_registry& rails,
    saas::tenant_capsule_store* capsules, gas_credit_fn gas_creditor,
    saas::event_spine* events) noexcept
    : rails_{&rails},
      capsules_{capsules},
      gas_creditor_{std::move(gas_creditor)},
      events_{events}
{
    // Seed per-instance sequence from wall-clock ms + instance counter so invoice/sub/refund
    // IDs never collide across process restarts or concurrent multi-instance nodes.
    static std::atomic<std::uint64_t> instance_counter{0};
    const auto salt = instance_counter.fetch_add(1, std::memory_order_relaxed) & 0xFFULL;
    const auto epoch_bits = static_cast<std::uint64_t>(now_ms()) & 0xFFFFFFFFFFULL;
    sequence_.store((epoch_bits << 20U) | (salt << 12U), std::memory_order_relaxed);
}

billing_engine::invoice_pin::invoice_pin(billing_engine& owner, std::string_view id) : engine(owner)
{
    std::unique_lock lock{engine.mutex_};
    position = engine.pinned_.emplace(id);
}

billing_engine::invoice_pin::~invoice_pin()
{
    std::unique_lock lock{engine.mutex_};
    engine.pinned_.erase(position);
}

void billing_engine::trim_cache(std::size_t history_limit, std::size_t fact_limit)
{
    // Only evict projections backed by a durable source of truth.
    if (!sink_.commit_atomic || !sink_.load_invoice || !sink_.load_subscription ||
        !sink_.load_refund || !sink_.refund_by_key || !sink_.lookup_checkout) return;
    ledger_.trim_history(history_limit);
    std::unique_lock lock{mutex_};
    while (processed_facts_.size() > fact_limit)
    {
        processed_facts_.erase(processed_facts_.begin());
        ++evictions_;
    }
    for (auto it = refunds_.begin(); refunds_.size() > history_limit && it != refunds_.end();)
    {
        const auto& r = it->second;
        if (r.status == refund_status::pending || pinned_.contains(r.invoice_id)) { ++it; continue; }
        refund_idem_.erase({r.tenant_id, r.idempotency_key});
        it = refunds_.erase(it);
        ++evictions_;
    }
    for (auto it = invoices_.begin(); invoices_.size() > history_limit && it != invoices_.end();)
    {
        const auto& row = it->second;
        const checkout_key key{row.tenant_id, row.idempotency_key};
        if (row.status == invoice_status::open || row.pending_refund_minor ||
            pinned_.contains(row.invoice_id) || opening_.contains(key) || unresolved_.contains(key))
        { ++it; continue; }
        invoice_idem_.erase(key);
        it = invoices_.erase(it);
        ++evictions_;
    }
    if (subscriptions_.size() > history_limit)
    {
        std::set<std::string_view> referenced;
        for (const auto& [_, inv] : invoices_) referenced.insert(inv.subscription_id);
        for (auto it = subscriptions_.begin(); subscriptions_.size() > history_limit && it != subscriptions_.end();)
        {
            if (it->second.status != subscription_status::canceled || referenced.contains(it->first))
            { ++it; continue; }
            it = subscriptions_.erase(it);
            ++evictions_;
        }
    }
}

auto billing_engine::cache_metrics() const -> std::string
{
    std::shared_lock lock{mutex_};
    return std::format("cnetboot_billing_cached_invoices {}\ncnetboot_billing_cached_subscriptions {}\n"
        "cnetboot_billing_cached_refunds {}\ncnetboot_billing_cached_events {}\n"
        "cnetboot_billing_unresolved_checkouts {}\ncnetboot_billing_cache_evictions_total {}\n",
        invoices_.size(), subscriptions_.size(), refunds_.size(), processed_facts_.size(),
        unresolved_.size(), evictions_);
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

void billing_engine::hydrate(const billing_snapshot& snapshot)
{
    std::unique_lock lock{mutex_};
    for (const auto& sub : snapshot.subscriptions)
        subscriptions_.insert_or_assign(sub.subscription_id, sub);
    for (const auto& inv : snapshot.invoices)
    {
        invoices_.insert_or_assign(inv.invoice_id, inv);
        if (!inv.idempotency_key.empty())
            invoice_idem_.insert_or_assign(std::pair{inv.tenant_id, inv.idempotency_key}, inv.invoice_id);
    }
    for (const auto& ref : snapshot.refunds)
    {
        refunds_.insert_or_assign(ref.refund_id, ref);
        if (!ref.idempotency_key.empty())
            refund_idem_.insert_or_assign(std::pair{ref.tenant_id, ref.idempotency_key}, ref.refund_id);
    }
    for (const auto& fact_key : snapshot.processed_facts)
        processed_facts_.insert(fact_key);

    const auto floor_seq = static_cast<std::uint64_t>(
        invoices_.size() + subscriptions_.size() + refunds_.size());
    auto current = sequence_.load(std::memory_order_relaxed);
    while (current < floor_seq &&
        !sequence_.compare_exchange_weak(current, floor_seq, std::memory_order_relaxed))
    {
    }
}

void billing_engine::register_plan(plan_definition plan)
{
    if (plan.plan_id.empty())
        return;
    std::unique_lock lock{mutex_};
    plans_[plan.plan_id] = std::move(plan);
}

auto billing_engine::create_subscription_checkout(const saas::tenant_scope& scope,
    std::string_view plan_id, std::string_view rail_name,
    std::string idempotency_key, std::string return_url)
    -> cnetmod::task<std::expected<checkout_result, error_code>>
{
    if (idempotency_key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto rail = rails_->find(rail_name);
    if (!rail)
        co_return std::unexpected{error_code::request_invalid_argument};

    plan_definition plan;
    invoice_record invoice;
    subscription_record sub;
    bool already_created = false;
    const checkout_key idem_key{std::string{scope.tenant_id()}, idempotency_key};
    struct reservation {
        billing_engine& engine;
        const checkout_key& key;
        bool owned{};
        bool uncertain{};
        ~reservation()
        {
            if (!owned) return;
            std::unique_lock lock{engine.mutex_};
            auto node = engine.opening_.extract(key);
            if (uncertain) engine.unresolved_.insert(std::move(node));
        }
    } pending{*this, idem_key};
    std::optional<std::string> known_id;
    bool reconcile = false;

    {
        std::unique_lock lock{mutex_};
        reconcile = unresolved_.contains(idem_key);
        if (!opening_.insert(idem_key).second)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        pending.owned = true;
        const auto plan_it = plans_.find(plan_id);
        if (plan_it == plans_.end())
            co_return std::unexpected{error_code::request_not_found};
        plan = plan_it->second;
        if (auto it = invoice_idem_.find(idem_key); it != invoice_idem_.end())
            known_id = it->second;
    }
    if (sink_.lookup_checkout)
    {
        auto row = co_await sink_.lookup_checkout(idem_key.first, idem_key.second, return_url);
        if (!row)
            co_return std::unexpected{reconcile ? error_code::system_commit_unknown : row.error()};
        if (*row)
        {
            const auto& inv = (**row).invoice;
            if (inv.tenant_id != idem_key.first || inv.idempotency_key != idem_key.second ||
                inv.plan_id != plan_id || inv.rail_name != rail->name() || inv.status != invoice_status::open)
                co_return std::unexpected{error_code::request_idempotency_conflict};
            // A replay can recover a lost commit reply. Keep the open invoice
            // available to the reconciler without overwriting a newer webhook.
            std::unique_lock lock{mutex_};
            invoices_.try_emplace(inv.invoice_id, inv);
            invoice_idem_.try_emplace(idem_key, inv.invoice_id);
            subscriptions_.try_emplace(inv.subscription_id, (**row).subscription);
            unresolved_.erase(idem_key);
            co_return std::move(**row);
        }
        if (known_id) co_return std::unexpected{error_code::system_commit_unknown};
    }
    // A bounded startup snapshot can omit an older key. Resolve it before
    // contacting the provider, without holding a lock across I/O.
    if (!known_id && sink_.checkout_invoice_id)
    {
        auto id = co_await sink_.checkout_invoice_id(idem_key.first, idem_key.second);
        if (!id && reconcile) co_return std::unexpected{error_code::system_commit_unknown};
        if (!id) co_return std::unexpected{error_code::upstream_unavailable};
        known_id = std::move(*id);
    }
    // An absent row does not prove rollback after losing a commit reply.
    if (reconcile && !known_id)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (known_id)
    {
        auto loaded = co_await ensure_loaded(*known_id, {});
        if (!loaded) co_return std::unexpected{loaded.error()};
    }
    {
        std::unique_lock lock{mutex_};
        if (known_id && !invoice_idem_.contains(idem_key))
            co_return std::unexpected{error_code::request_idempotency_conflict};

        if (const auto existing = invoice_idem_.find(idem_key); existing != invoice_idem_.end())
        {
            invoice = invoices_.at(existing->second);
            if (invoice.plan_id != plan_id || invoice.rail_name != rail->name())
                co_return std::unexpected{error_code::request_idempotency_conflict};
            const auto previous = subscriptions_.find(invoice.subscription_id);
            if (previous == subscriptions_.end())
                co_return std::unexpected{error_code::upstream_unavailable};
            sub = previous->second;
            unresolved_.erase(idem_key);
            already_created = true;
        }
        else
        {
            const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
            const auto sub_id = std::format("sub-{}-{}", scope.tenant_id(), seq);
            const auto inv_id = std::format("inv-{}-{}", scope.tenant_id(), seq);

            sub = subscription_record{
                .subscription_id = sub_id,
                .tenant_id = std::string{scope.tenant_id()},
                .plan_id = plan.plan_id,
                .status = subscription_status::trialing,
                .rail_name = std::string{rail->name()},
            };
            invoice = invoice_record{
                .invoice_id = inv_id,
                .tenant_id = std::string{scope.tenant_id()},
                .subscription_id = sub_id,
                .plan_id = plan.plan_id,
                .status = invoice_status::open,
                .amount = plan.price,
                .rail_name = std::string{rail->name()},
                .idempotency_key = idempotency_key,
            };
        }
    }

    // Never start a provider checkout with a partially configured split writer.
    if (!already_created && !sink_.commit_checkout && (sink_.save_invoice || sink_.save_subscription) &&
        (!sink_.transaction || !sink_.save_invoice || !sink_.save_subscription))
        co_return std::unexpected{error_code::upstream_unavailable};

    if (already_created && invoice.status != invoice_status::open)
        co_return std::unexpected{error_code::request_idempotency_conflict};
    if (sink_.begin_checkout)
    {
        auto previous = co_await sink_.begin_checkout(invoice, return_url, already_created);
        if (!previous) co_return std::unexpected{previous.error()};
        if (*previous) co_return checkout_result{invoice, sub, std::move(**previous)};
    }
    if (already_created)
    {
        std::shared_lock lock{mutex_};
        auto it = local_sessions_.find(idem_key);
        if (it == local_sessions_.end() || it->second.first != return_url)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        co_return checkout_result{invoice, sub, it->second.second};
    }

    auto session = co_await rail->create_checkout(checkout_request{
        .invoice_id = invoice.invoice_id,
        .tenant_id = invoice.tenant_id,
        .description = plan.name,
        .amount = invoice.amount,
        .return_url = return_url,
        .idempotency_key = std::move(idempotency_key),
    });
    if (!session)
    {
        pending.uncertain = static_cast<bool>(sink_.begin_checkout);
        co_return std::unexpected{pending.uncertain ? error_code::system_commit_unknown :
            error_code::upstream_unavailable};
    }

    {
        invoice.external_payment_id = session->external_payment_id;

        auto persist_all = [&]() -> cnetmod::task<std::expected<void, std::string>>
        {
            if (sink_.save_subscription)
            {
                const auto saved_sub = co_await sink_.save_subscription(sub);
                if (!saved_sub)
                    co_return std::unexpected{saved_sub.error()};
            }
            if (sink_.save_invoice)
            {
                const auto saved_inv = co_await sink_.save_invoice(invoice);
                if (!saved_inv)
                    co_return std::unexpected{saved_inv.error()};
            }
            co_return {};
        };

        std::expected<void, std::string> persisted{};
        tx::transaction_report checkout;
        if (sink_.commit_checkout)
        {
            auto result = co_await sink_.commit_checkout(invoice, sub, *session);
            if (!result)
            {
                pending.uncertain = sink_.begin_checkout || result.error() == error_code::system_commit_unknown;
                co_return std::unexpected{pending.uncertain ? error_code::system_commit_unknown : result.error()};
            }
        }
        else if (sink_.transaction != nullptr)
        {
            tx::unit_of_work uow{*sink_.transaction};
            persisted = co_await uow.execute<void>(
                [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>>
                {
                    co_return co_await persist_all();
                }, &checkout);
            if (checkout.state == tx::transaction_state::commit_unknown)
            {
                pending.uncertain = true;
                co_return std::unexpected{error_code::system_commit_unknown};
            }
        }
        else
        {
            persisted = co_await persist_all();
        }
        if (!persisted)
            co_return std::unexpected{error_code::upstream_unavailable};

        std::unique_lock lock{mutex_};
        subscriptions_.insert_or_assign(sub.subscription_id, sub);
        invoices_.insert_or_assign(invoice.invoice_id, invoice);
        invoice_idem_.insert_or_assign(idem_key, invoice.invoice_id);
        if (!sink_.begin_checkout) local_sessions_[idem_key] = {std::move(return_url), *session};
    }

    co_return checkout_result{
        .invoice = std::move(invoice),
        .subscription = std::move(sub),
        .session = std::move(*session),
    };
}

auto billing_engine::ensure_loaded(std::string_view invoice_id, std::string_view refund_id)
    -> cnetmod::task<std::expected<void, error_code>>
{
    bool need_invoice = false;
    bool need_refund = false;
    std::string sub_id;

    {
        std::shared_lock lock{mutex_};
        if (!invoice_id.empty())
        {
            if (const auto it = invoices_.find(invoice_id); it == invoices_.end())
                need_invoice = true;
            else
                sub_id = it->second.subscription_id;
        }
        if (!refund_id.empty() && !refunds_.contains(refund_id))
            need_refund = true;
    }

    if (need_invoice && sink_.load_invoice)
    {
        const auto loaded = co_await sink_.load_invoice(invoice_id);
        if (!loaded)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (loaded->has_value())
        {
            const auto& inv = **loaded;
            sub_id = inv.subscription_id;
            std::unique_lock lock{mutex_};
            if (!invoices_.contains(inv.invoice_id))
            {
                if (!inv.idempotency_key.empty())
                    invoice_idem_.emplace(std::pair{inv.tenant_id, inv.idempotency_key}, inv.invoice_id);
                invoices_.emplace(inv.invoice_id, inv);
            }
        }
    }

    if (!sub_id.empty() && sink_.load_subscription)
    {
        bool need_sub = false;
        {
            std::shared_lock lock{mutex_};
            need_sub = !subscriptions_.contains(sub_id);
        }
        if (need_sub)
        {
            const auto loaded = co_await sink_.load_subscription(sub_id);
            if (!loaded)
                co_return std::unexpected{error_code::upstream_unavailable};
            if (loaded->has_value())
            {
                std::unique_lock lock{mutex_};
                subscriptions_.try_emplace((*loaded)->subscription_id, **loaded);
            }
        }
    }

    if (need_refund && sink_.load_refund)
    {
        const auto loaded = co_await sink_.load_refund(refund_id);
        if (!loaded)
            co_return std::unexpected{error_code::upstream_unavailable};
        if (loaded->has_value())
        {
            const auto& ref = **loaded;
            std::unique_lock lock{mutex_};
            if (!refunds_.contains(ref.refund_id))
            {
                if (!ref.idempotency_key.empty())
                    refund_idem_.emplace(std::pair{ref.tenant_id, ref.idempotency_key}, ref.refund_id);
                refunds_.emplace(ref.refund_id, ref);
            }
        }
    }

    co_return {};
}

auto billing_engine::request_refund(const saas::tenant_scope& scope,
    std::string_view invoice_id, std::int64_t amount_minor, std::string reason,
    clawback_policy clawback, std::string idempotency_key)
    -> cnetmod::task<std::expected<refund_record, error_code>>
{
    if (amount_minor <= 0 || idempotency_key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    invoice_pin pending_pin{*this, invoice_id};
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
        if (!previous) co_return std::unexpected{error_code::upstream_unavailable};
        if (*previous) co_return replay(**previous);
    }
    std::optional<invoice_record> current;
    if (sink_.reserve_refund && sink_.load_invoice)
    {
        auto row = co_await sink_.load_invoice(invoice_id);
        if (!row) co_return std::unexpected{error_code::upstream_unavailable};
        if (!*row) co_return std::unexpected{error_code::request_not_found};
        current = std::move(*row);
    }
    else if (const auto loaded = co_await ensure_loaded(invoice_id, {}); !loaded)
        co_return std::unexpected{loaded.error()};
    {
        std::unique_lock lock{mutex_};
        if (!sink_.refund_by_key)
        {
            if (const auto it = refund_idem_.find(idem_key); it != refund_idem_.end())
                co_return replay(refunds_.at(it->second));
        }

        const auto inv_it = invoices_.find(invoice_id);
        if (!current && inv_it == invoices_.end())
            co_return std::unexpected{error_code::request_not_found};

        // The durable path uses one fresh snapshot without warming unrelated
        // cache entries. Publish only after the reservation commits.
        auto inv = current ? std::move(*current) : inv_it->second;
        if (!scope.is_system_admin() && inv.tenant_id != scope.tenant_id())
            co_return std::unexpected{error_code::request_not_found};
        if (inv.status != invoice_status::paid &&
            inv.status != invoice_status::partially_refunded)
            co_return std::unexpected{error_code::request_invalid_argument};

        // Local fast rejection. The transactional store owns the final decision.
        if (!rails_->find(inv.rail_name)) co_return std::unexpected{error_code::upstream_unavailable};
        if (sink_.reserve_refund && inv.pending_refund_minor != 0)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        if (amount_minor > inv.refundable_minor())
            co_return std::unexpected{error_code::request_idempotency_conflict};

        inv.pending_refund_minor += amount_minor;
        updated_invoice = inv;
        const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
        refund = refund_record{
            .refund_id = std::format("ref-{}-{}", inv.tenant_id, seq),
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
            inv_it->second = updated_invoice;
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
        if (!reserved) co_return std::unexpected{reserved.error()};
        std::unique_lock lock{mutex_};
        invoices_.insert_or_assign(updated_invoice.invoice_id, updated_invoice);
        refunds_.emplace(refund.refund_id, refund);
        refund_idem_.emplace(idem_key, refund.refund_id);
    }
    auto receipt = co_await rail->create_refund(refund_command{
        .refund_id = refund.refund_id,
        .invoice_id = refund.invoice_id,
        .external_payment_id = external_payment_id,
        .amount = refund.amount,
        .reason = refund.reason,
        .idempotency_key = refund.idempotency_key,
    });

    if (!receipt)
    {
        // A gateway transport error cannot prove that the transfer failed.
        // Retain the durable reservation until a confirmed outcome arrives.
        if (sink_.reserve_refund) co_return std::unexpected{error_code::system_commit_unknown};
        std::unique_lock lock{mutex_};
        invoices_.at(refund.invoice_id).pending_refund_minor -= refund.amount.minor;
        refunds_.at(refund.refund_id).status = refund_status::failed;
        co_return std::unexpected{error_code::upstream_unavailable};
    }

    refund.external_refund_id = receipt->external_refund_id;
    {
        std::unique_lock lock{mutex_};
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
        const auto settled = co_await ingest_fact(payment_fact{
            .rail_name = refund.rail_name,
            .provider_event_id = std::format("sync_refund_{}", refund.refund_id),
            .kind = payment_fact_kind::refund_succeeded,
            .invoice_id = refund.invoice_id,
            .refund_id = refund.refund_id,
            .external_refund_id = receipt->external_refund_id,
            .amount = refund.amount,
            .occurred_at_ms = now_ms(),
        });
        if (!settled)
            co_return std::unexpected{settled.error()};
        std::shared_lock lock{mutex_};
        refund = refunds_.at(refund.refund_id);
    }

    co_return refund;
}

auto billing_engine::ingest_fact(const payment_fact& fact)
    -> cnetmod::task<std::expected<settlement_outcome, error_code>>
{
    if (fact.rail_name.empty() || fact.provider_event_id.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    struct planned_transition
    {
        bool applied{false};
        std::optional<invoice_record> invoice;
        std::optional<subscription_record> subscription;
        std::optional<refund_record> refund;
        std::optional<journal_entry> journal;
        std::optional<saas::tenant_capsule> capsule;
        std::optional<saas::tenant_event> event;
        std::string tenant_id;
        std::int64_t gas_credit{0};
        std::int64_t gas_clawback{0};
    };

    invoice_pin pending_pin{*this, fact.invoice_id};
    const auto dedup_key = std::pair{fact.rail_name, fact.provider_event_id};
    planned_transition plan;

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

    // Phase 1: Pure validation & candidate computation under shared lock (zero in-memory mutation).
    {
        std::shared_lock lock{mutex_};
        if (processed_facts_.contains(dedup_key))
            co_return settlement_outcome{.deduplicated = true, .applied = false};

        if (fact.kind == payment_fact_kind::payment_succeeded ||
            fact.kind == payment_fact_kind::subscription_renewed)
        {
            const auto inv_it = invoices_.find(fact.invoice_id);
            if (inv_it != invoices_.end() && inv_it->second.status == invoice_status::open)
            {
                auto next_inv = inv_it->second;
                const auto captured = fact.amount.minor > 0 ? fact.amount.minor : next_inv.amount.minor;
                next_inv.captured_minor = captured;
                next_inv.status = invoice_status::paid;
                if (!fact.external_payment_id.empty())
                    next_inv.external_payment_id = fact.external_payment_id;

                const auto now = fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms();
                plan.journal = journal_entry{
                    .journal_id = std::format("jrn-{}-{}", next_inv.tenant_id, fact.provider_event_id),
                    .tenant_id = next_inv.tenant_id,
                    .debit_account = std::format("gateway:{}:clearing", fact.rail_name),
                    .credit_account = "revenue:subscription",
                    .amount = {.minor = captured, .currency = next_inv.amount.currency},
                    .reference = next_inv.invoice_id,
                    .created_at_ms = now,
                };
                plan.invoice = next_inv;

                const auto sub_it = subscriptions_.find(next_inv.subscription_id);
                const auto plan_it = plans_.find(next_inv.plan_id);
                if (sub_it != subscriptions_.end() && plan_it != plans_.end())
                {
                    auto next_sub = sub_it->second;
                    const auto period_ms =
                        static_cast<std::int64_t>(plan_it->second.interval_days) * 86'400'000LL;
                    next_sub.status = subscription_status::active;
                    next_sub.current_period_start_ms = now;
                    next_sub.current_period_end_ms = now + period_ms;
                    plan.subscription = next_sub;

                    if (capsules_ != nullptr)
                    {
                        auto upgraded = plan_it->second.capsule_template;
                        upgraded.tenant_id = next_inv.tenant_id;
                        upgraded.plan = plan_it->second.plan_id;
                        if (const auto prev = capsules_->find(next_inv.tenant_id))
                            upgraded.version = prev->version + 1;
                        plan.capsule = std::move(upgraded);
                    }
                    if (plan_it->second.included_gas > 0)
                        plan.gas_credit = plan_it->second.included_gas;
                }

                plan.tenant_id = next_inv.tenant_id;
                plan.event = saas::tenant_event{
                    .event_type = "billing.invoice.paid",
                    .aggregate_type = "invoice",
                    .aggregate_id = next_inv.invoice_id,
                    .payload_json = std::format(R"({{"invoiceId":"{}","amountMinor":{},"rail":"{}"}})",
                        next_inv.invoice_id, captured, fact.rail_name),
                };
                plan.applied = true;
            }
        }
        else if (fact.kind == payment_fact_kind::refund_succeeded)
        {
            const auto inv_it = invoices_.find(fact.invoice_id);
            if (inv_it == invoices_.end())
                co_return settlement_outcome{.deduplicated = false, .applied = false};

            auto next_inv = reserved_invoice.value_or(inv_it->second);
            auto refund_amount = fact.amount.minor;
            clawback_policy policy = clawback_policy::immediate_downgrade;

            if (const auto ref_it = refunds_.find(fact.refund_id); ref_it != refunds_.end())
            {
                if (ref_it->second.invoice_id != fact.invoice_id || ref_it->second.rail_name != fact.rail_name)
                    co_return std::unexpected{error_code::request_idempotency_conflict};
                if (ref_it->second.status != refund_status::pending)
                    co_return settlement_outcome{.deduplicated = false, .applied = false};
                auto next_ref = ref_it->second;
                refund_amount = next_ref.amount.minor;
                policy = next_ref.clawback;
                next_ref.status = refund_status::succeeded;
                plan.refund = std::move(next_ref);
                next_inv.pending_refund_minor = std::max<std::int64_t>(
                    0, next_inv.pending_refund_minor - refund_amount);
            }

            if (refund_amount <= 0 || refund_amount > next_inv.captured_minor - next_inv.refunded_minor -
                next_inv.pending_refund_minor)
                co_return std::unexpected{error_code::request_idempotency_conflict};

            next_inv.refunded_minor += refund_amount;
            const bool fully_refunded = (next_inv.refunded_minor >= next_inv.captured_minor);
            next_inv.status = fully_refunded
                ? invoice_status::refunded
                : invoice_status::partially_refunded;
            plan.invoice = next_inv;

            const auto now = fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms();
            plan.journal = journal_entry{
                .journal_id = std::format("jrn-ref-{}-{}", next_inv.tenant_id, fact.provider_event_id),
                .tenant_id = next_inv.tenant_id,
                .debit_account = "contra:refund",
                .credit_account = std::format("gateway:{}:clearing", fact.rail_name),
                .amount = {.minor = refund_amount, .currency = next_inv.amount.currency},
                .reference = fact.refund_id.empty() ? next_inv.invoice_id : fact.refund_id,
                .created_at_ms = now,
            };

            if (fully_refunded && policy == clawback_policy::immediate_downgrade)
            {
                if (const auto sub_it = subscriptions_.find(next_inv.subscription_id);
                    sub_it != subscriptions_.end())
                {
                    auto next_sub = sub_it->second;
                    next_sub.status = subscription_status::canceled;
                    plan.subscription = std::move(next_sub);
                }
                if (capsules_ != nullptr)
                {
                    saas::tenant_capsule downgraded{
                        .tenant_id = next_inv.tenant_id,
                        .plan = "free",
                        .allow_thinking = false,
                        .allow_fast_mode = false,
                        .max_concurrent_streams = 1,
                    };
                    if (const auto prev = capsules_->find(next_inv.tenant_id))
                        downgraded.version = prev->version + 1;
                    plan.capsule = std::move(downgraded);
                }
                if (const auto plan_it = plans_.find(next_inv.plan_id);
                    plan_it != plans_.end() && plan_it->second.included_gas > 0)
                {
                    plan.gas_clawback = plan_it->second.included_gas;
                }
            }

            plan.tenant_id = next_inv.tenant_id;
            plan.event = saas::tenant_event{
                .event_type = "billing.refund.succeeded",
                .aggregate_type = "refund",
                .aggregate_id = fact.refund_id,
                .payload_json = std::format(R"({{"invoiceId":"{}","refundMinor":{},"fullyRefunded":{}}})",
                    next_inv.invoice_id, refund_amount, fully_refunded ? "true" : "false"),
            };
            plan.applied = true;
        }
        else if (fact.kind == payment_fact_kind::refund_failed)
        {
            if (const auto ref_it = refunds_.find(fact.refund_id);
                ref_it != refunds_.end() && ref_it->second.status == refund_status::pending)
            {
                auto next_ref = ref_it->second;
                next_ref.status = refund_status::failed;
                plan.refund = next_ref;
                if (const auto inv_it = invoices_.find(next_ref.invoice_id);
                    inv_it != invoices_.end())
                {
                    auto next_inv = reserved_invoice.value_or(inv_it->second);
                    next_inv.pending_refund_minor = std::max<std::int64_t>(
                        0, next_inv.pending_refund_minor - next_ref.amount.minor);
                    plan.invoice = std::move(next_inv);
                }
                plan.applied = true;
            }
        }
        else if (fact.kind == payment_fact_kind::subscription_canceled)
        {
            if (const auto sub_it = subscriptions_.find(fact.subscription_id);
                sub_it != subscriptions_.end())
            {
                auto next_sub = sub_it->second;
                next_sub.status = subscription_status::canceled;
                plan.subscription = std::move(next_sub);
                plan.applied = true;
            }
        }
    }

    if (plan.event)
        plan.event->event_id = std::format("billing:{}:{}:{}", fact.rail_name.size(), fact.rail_name, fact.provider_event_id);

    // Phase 2: Durable transactional write FIRST (DB is authoritative; zero swallowed errors).
    bool db_deduplicated = false;
    auto durable = std::make_shared<tx::transaction_report>();
    auto run_durable_writes = [&]() -> cnetmod::task<std::expected<void, std::string>>
    {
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
            {
                bundle.outbox = outbox::outbox_event{
                    .tenant_id = plan.tenant_id.empty() ? std::string{"default"} : plan.tenant_id,
                    .aggregate_type = plan.event->aggregate_type,
                    .aggregate_id = plan.event->aggregate_id,
                    .event_type = plan.event->event_type,
                    .payload_json = plan.event->payload_json,
                    .event_key = plan.event->event_id,
                    .next_attempt_at_ms = now_ms(),
                };
            }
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
            const auto r = co_await sink_.append_outbox(outbox::outbox_event{
                .tenant_id = plan.tenant_id.empty() ? std::string{"default"} : plan.tenant_id,
                .aggregate_type = plan.event->aggregate_type,
                .aggregate_id = plan.event->aggregate_id,
                .event_type = plan.event->event_type,
                .payload_json = plan.event->payload_json,
                    .event_key = plan.event->event_id,
                .next_attempt_at_ms = now_ms(),
            });
            if (!r)
                co_return std::unexpected{r.error()};
        }
        co_return {};
    };

    auto commit_in_memory = [&]()
    {
        std::unique_lock lock{mutex_};
        processed_facts_.insert(dedup_key);
        if (!plan.applied)
            return;
        if (plan.invoice)
            invoices_.insert_or_assign(plan.invoice->invoice_id, *plan.invoice);
        if (plan.subscription)
            subscriptions_.insert_or_assign(plan.subscription->subscription_id, *plan.subscription);
        if (plan.refund)
            refunds_.insert_or_assign(plan.refund->refund_id, *plan.refund);
        if (plan.journal)
        {
            (void)ledger_.post(plan.journal->tenant_id, plan.journal->debit_account,
                plan.journal->credit_account, plan.journal->amount, plan.journal->reference);
        }
        if (plan.capsule && capsules_ != nullptr)
            capsules_->put(*plan.capsule);
        if (plan.gas_credit > 0 && gas_creditor_)
            gas_creditor_(plan.tenant_id, plan.gas_credit);
        if (plan.gas_clawback > 0 && gas_clawback_)
            gas_clawback_(plan.tenant_id, plan.gas_clawback);
    };

    auto publish_event = [&]() -> cnetmod::task<void>
    {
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
            [&](tx::transaction_scope& scope) -> cnetmod::task<std::expected<void, std::string>>
            {
                const auto wrote = co_await run_durable_writes();
                if (!wrote)
                    co_return std::unexpected{wrote.error()};
                if (!db_deduplicated)
                {
                    scope.after_commit([&]() -> cnetmod::task<void>
                    {
                        commit_in_memory();
                        co_await publish_event();
                    });
                }
                co_return {};
            }, &outer);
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
            commit_in_memory();
            co_await publish_event();
        }
    }

    if (db_deduplicated)
    {
        std::unique_lock lock{mutex_};
        processed_facts_.insert(dedup_key);
        co_return settlement_outcome{.deduplicated = true, .applied = false};
    }

    co_return settlement_outcome{.deduplicated = false, .applied = plan.applied};
}

auto billing_engine::reconcile_open_invoices(std::stop_token stop) -> cnetmod::task<std::size_t>
{
    std::vector<invoice_record> open_list;
    {
        std::shared_lock lock{mutex_};
        for (const auto& [_, inv] : invoices_)
            if (inv.status == invoice_status::open)
                open_list.push_back(inv);
    }

    std::size_t reconciled = 0;
    for (const auto& inv : open_list)
    {
        if (stop.stop_requested()) break;
        const auto rail = rails_->find(inv.rail_name);
        if (!rail)
            continue;
        const auto polled = co_await rail->query_status(inv.invoice_id, inv.external_payment_id);
        if (!polled || !polled->has_value())
            continue;
        if (stop.stop_requested()) break;
        const auto settled = co_await ingest_fact(**polled);
        if (settled && settled->applied)
            ++reconciled;
    }
    co_return reconciled;
}

auto billing_engine::find_invoice(const saas::tenant_scope& scope,
    std::string_view invoice_id) const -> std::expected<invoice_record, error_code>
{
    std::shared_lock lock{mutex_};
    const auto it = invoices_.find(invoice_id);
    if (it == invoices_.end())
        return std::unexpected{error_code::request_not_found};
    if (!scope.is_system_admin() && it->second.tenant_id != scope.tenant_id())
        return std::unexpected{error_code::request_not_found};
    return it->second;
}

auto billing_engine::get_invoice(const saas::tenant_scope& scope,
    std::string_view invoice_id) -> cnetmod::task<std::expected<invoice_record, error_code>>
{
    if (sink_.load_invoice)
    {
        auto loaded = co_await sink_.load_invoice(invoice_id);
        if (!loaded) co_return std::unexpected{error_code::upstream_unavailable};
        if (!*loaded || (!scope.is_system_admin() && (**loaded).tenant_id != scope.tenant_id()))
            co_return std::unexpected{error_code::request_not_found};
        co_return std::move(**loaded);
    }
    co_return find_invoice(scope, invoice_id);
}

auto billing_engine::find_subscription(const saas::tenant_scope& scope,
    std::string_view subscription_id) const -> std::expected<subscription_record, error_code>
{
    std::shared_lock lock{mutex_};
    const auto it = subscriptions_.find(subscription_id);
    if (it == subscriptions_.end())
        return std::unexpected{error_code::request_not_found};
    if (!scope.is_system_admin() && it->second.tenant_id != scope.tenant_id())
        return std::unexpected{error_code::request_not_found};
    return it->second;
}

auto billing_engine::get_subscription(const saas::tenant_scope& scope,
    std::string_view subscription_id)
    -> cnetmod::task<std::expected<subscription_record, error_code>>
{
    if (sink_.load_subscription)
    {
        auto loaded = co_await sink_.load_subscription(subscription_id);
        if (!loaded) co_return std::unexpected{error_code::upstream_unavailable};
        if (!*loaded || (!scope.is_system_admin() && (**loaded).tenant_id != scope.tenant_id()))
            co_return std::unexpected{error_code::request_not_found};
        co_return std::move(**loaded);
    }
    co_return find_subscription(scope, subscription_id);
}

} // namespace cnetboot::billing
