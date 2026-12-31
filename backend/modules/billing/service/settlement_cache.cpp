module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;

} // namespace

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
