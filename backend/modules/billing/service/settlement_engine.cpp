
module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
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

void billing_engine::set_persistence_sink(settlement_persistence_sink sink) noexcept
{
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

    {
        std::unique_lock lock{mutex_};
        const auto plan_it = plans_.find(plan_id);
        if (plan_it == plans_.end())
            co_return std::unexpected{error_code::request_not_found};
        plan = plan_it->second;

        const auto idem_key = std::pair{std::string{scope.tenant_id()}, idempotency_key};
        if (const auto existing = invoice_idem_.find(idem_key); existing != invoice_idem_.end())
        {
            invoice = invoices_.at(existing->second);
            sub = subscriptions_.at(invoice.subscription_id);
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
            subscriptions_.emplace(sub_id, sub);
            invoices_.emplace(inv_id, invoice);
            invoice_idem_.emplace(idem_key, inv_id);
        }
    }

    auto session = co_await rail->create_checkout(checkout_request{
        .invoice_id = invoice.invoice_id,
        .tenant_id = invoice.tenant_id,
        .description = plan.name,
        .amount = invoice.amount,
        .return_url = std::move(return_url),
        .idempotency_key = std::move(idempotency_key),
    });
    if (!session)
        co_return std::unexpected{error_code::upstream_unavailable};

    if (!already_created)
    {
        {
            std::unique_lock lock{mutex_};
            invoices_.at(invoice.invoice_id).external_payment_id = session->external_payment_id;
            invoice.external_payment_id = session->external_payment_id;
        }
        if (sink_.save_subscription)
            (void)co_await sink_.save_subscription(sub);
        if (sink_.save_invoice)
            (void)co_await sink_.save_invoice(invoice);
    }

    co_return checkout_result{
        .invoice = std::move(invoice),
        .subscription = std::move(sub),
        .session = std::move(*session),
    };
}

auto billing_engine::request_refund(const saas::tenant_scope& scope,
    std::string_view invoice_id, std::int64_t amount_minor, std::string reason,
    clawback_policy clawback, std::string idempotency_key)
    -> cnetmod::task<std::expected<refund_record, error_code>>
{
    if (amount_minor <= 0 || idempotency_key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    refund_record refund;
    std::string external_payment_id;
    std::string rail_name;

    {
        std::unique_lock lock{mutex_};
        const auto idem_key = std::pair{std::string{scope.tenant_id()}, idempotency_key};
        if (const auto it = refund_idem_.find(idem_key); it != refund_idem_.end())
            co_return refunds_.at(it->second);

        const auto inv_it = invoices_.find(invoice_id);
        if (inv_it == invoices_.end() ||
            (!scope.is_system_admin() && inv_it->second.tenant_id != scope.tenant_id()))
            co_return std::unexpected{error_code::request_not_found};

        auto& inv = inv_it->second;
        if (inv.status != invoice_status::paid &&
            inv.status != invoice_status::partially_refunded)
            co_return std::unexpected{error_code::request_invalid_argument};

        // Strict conservation guard: mathematically prevents concurrent over-refund.
        if (amount_minor > inv.refundable_minor())
            co_return std::unexpected{error_code::request_idempotency_conflict};

        inv.pending_refund_minor += amount_minor;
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
        refunds_.emplace(refund.refund_id, refund);
        refund_idem_.emplace(idem_key, refund.refund_id);
    }

    const auto rail = rails_->find(rail_name);
    if (!rail)
        co_return std::unexpected{error_code::upstream_unavailable};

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
        // Roll back pending refund hold cleanly on upstream failure.
        std::unique_lock lock{mutex_};
        invoices_.at(refund.invoice_id).pending_refund_minor -= refund.amount.minor;
        refunds_.at(refund.refund_id).status = refund_status::failed;
        co_return std::unexpected{error_code::upstream_unavailable};
    }

    {
        std::unique_lock lock{mutex_};
        refunds_.at(refund.refund_id).external_refund_id = receipt->external_refund_id;
        refund.external_refund_id = receipt->external_refund_id;
    }

    if (receipt->settled_immediately)
    {
        (void)co_await ingest_fact(payment_fact{
            .rail_name = refund.rail_name,
            .provider_event_id = std::format("sync_refund_{}", refund.refund_id),
            .kind = payment_fact_kind::refund_succeeded,
            .invoice_id = refund.invoice_id,
            .refund_id = refund.refund_id,
            .external_refund_id = receipt->external_refund_id,
            .amount = refund.amount,
            .occurred_at_ms = now_ms(),
        });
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

    std::optional<saas::tenant_event> to_publish;
    std::string publish_tenant;
    std::optional<invoice_record> persist_invoice;
    std::optional<subscription_record> persist_subscription;
    std::optional<refund_record> persist_refund;
    std::optional<journal_entry> persist_journal;
    std::optional<saas::tenant_capsule> persist_capsule;

    {
        std::unique_lock lock{mutex_};
        const auto dedup_key = std::pair{fact.rail_name, fact.provider_event_id};
        if (!processed_facts_.insert(dedup_key).second)
            co_return settlement_outcome{.deduplicated = true, .applied = false};

        if (fact.kind == payment_fact_kind::payment_succeeded ||
            fact.kind == payment_fact_kind::subscription_renewed)
        {
            const auto inv_it = invoices_.find(fact.invoice_id);
            if (inv_it == invoices_.end())
                co_return settlement_outcome{.deduplicated = false, .applied = false};
            auto& inv = inv_it->second;
            if (inv.status != invoice_status::open)
                co_return settlement_outcome{.deduplicated = false, .applied = false};

            const auto captured = fact.amount.minor > 0 ? fact.amount.minor : inv.amount.minor;
            inv.captured_minor = captured;
            inv.status = invoice_status::paid;
            if (!fact.external_payment_id.empty())
                inv.external_payment_id = fact.external_payment_id;

            if (const auto posted = ledger_.post(inv.tenant_id,
                    std::format("gateway:{}:clearing", fact.rail_name),
                    "revenue:subscription",
                    {.minor = captured, .currency = inv.amount.currency},
                    inv.invoice_id))
            {
                persist_journal = *posted;
            }
            persist_invoice = inv;

            const auto sub_it = subscriptions_.find(inv.subscription_id);
            const auto plan_it = plans_.find(inv.plan_id);
            if (sub_it != subscriptions_.end() && plan_it != plans_.end())
            {
                const auto now = fact.occurred_at_ms > 0 ? fact.occurred_at_ms : now_ms();
                const auto period_ms = static_cast<std::int64_t>(plan_it->second.interval_days) * 86'400'000LL;
                sub_it->second.status = subscription_status::active;
                sub_it->second.current_period_start_ms = now;
                sub_it->second.current_period_end_ms = now + period_ms;
                persist_subscription = sub_it->second;

                if (capsules_ != nullptr)
                {
                    auto upgraded = plan_it->second.capsule_template;
                    upgraded.tenant_id = inv.tenant_id;
                    upgraded.plan = plan_it->second.plan_id;
                    if (const auto prev = capsules_->find(inv.tenant_id))
                        upgraded.version = prev->version + 1;
                    persist_capsule = upgraded;
                    capsules_->put(std::move(upgraded));
                }
                if (gas_creditor_ && plan_it->second.included_gas > 0)
                    gas_creditor_(inv.tenant_id, plan_it->second.included_gas);
            }

            publish_tenant = inv.tenant_id;
            to_publish = saas::tenant_event{
                .event_type = "billing.invoice.paid",
                .aggregate_type = "invoice",
                .aggregate_id = inv.invoice_id,
                .payload_json = std::format(R"({{"invoiceId":"{}","amountMinor":{},"rail":"{}"}})",
                    inv.invoice_id, captured, fact.rail_name),
            };
        }
        else if (fact.kind == payment_fact_kind::refund_succeeded)
        {
            const auto inv_it = invoices_.find(fact.invoice_id);
            if (inv_it == invoices_.end())
                co_return settlement_outcome{.deduplicated = false, .applied = false};
            auto& inv = inv_it->second;

            auto refund_amount = fact.amount.minor;
            clawback_policy policy = clawback_policy::immediate_downgrade;
            if (const auto ref_it = refunds_.find(fact.refund_id); ref_it != refunds_.end())
            {
                if (ref_it->second.status == refund_status::succeeded)
                    co_return settlement_outcome{.deduplicated = false, .applied = false};
                refund_amount = ref_it->second.amount.minor;
                policy = ref_it->second.clawback;
                ref_it->second.status = refund_status::succeeded;
                persist_refund = ref_it->second;
                inv.pending_refund_minor = std::max<std::int64_t>(
                    0, inv.pending_refund_minor - refund_amount);
            }

            if (refund_amount <= 0 || inv.refunded_minor + refund_amount > inv.captured_minor)
                co_return std::unexpected{error_code::request_idempotency_conflict};

            inv.refunded_minor += refund_amount;
            const bool fully_refunded = (inv.refunded_minor >= inv.captured_minor);
            inv.status = fully_refunded
                ? invoice_status::refunded
                : invoice_status::partially_refunded;
            persist_invoice = inv;

            if (const auto posted = ledger_.post(inv.tenant_id,
                    "contra:refund",
                    std::format("gateway:{}:clearing", fact.rail_name),
                    {.minor = refund_amount, .currency = inv.amount.currency},
                    fact.refund_id.empty() ? inv.invoice_id : fact.refund_id))
            {
                persist_journal = *posted;
            }

            if (fully_refunded && policy == clawback_policy::immediate_downgrade)
            {
                if (const auto sub_it = subscriptions_.find(inv.subscription_id);
                    sub_it != subscriptions_.end())
                {
                    sub_it->second.status = subscription_status::canceled;
                    persist_subscription = sub_it->second;
                }
                if (capsules_ != nullptr)
                {
                    saas::tenant_capsule downgraded{
                        .tenant_id = inv.tenant_id,
                        .plan = "free",
                        .allow_thinking = false,
                        .allow_fast_mode = false,
                        .max_concurrent_streams = 1,
                    };
                    if (const auto prev = capsules_->find(inv.tenant_id))
                        downgraded.version = prev->version + 1;
                    persist_capsule = downgraded;
                    capsules_->put(std::move(downgraded));
                }
                if (gas_clawback_)
                {
                    if (const auto plan_it = plans_.find(inv.plan_id);
                        plan_it != plans_.end() && plan_it->second.included_gas > 0)
                    {
                        gas_clawback_(inv.tenant_id, plan_it->second.included_gas);
                    }
                }
            }

            publish_tenant = inv.tenant_id;
            to_publish = saas::tenant_event{
                .event_type = "billing.refund.succeeded",
                .aggregate_type = "refund",
                .aggregate_id = fact.refund_id,
                .payload_json = std::format(R"({{"invoiceId":"{}","refundMinor":{},"fullyRefunded":{}}})",
                    inv.invoice_id, refund_amount, fully_refunded ? "true" : "false"),
            };
        }
        else if (fact.kind == payment_fact_kind::refund_failed)
        {
            if (const auto ref_it = refunds_.find(fact.refund_id); ref_it != refunds_.end())
            {
                if (ref_it->second.status == refund_status::pending)
                {
                    ref_it->second.status = refund_status::failed;
                    persist_refund = ref_it->second;
                    if (const auto inv_it = invoices_.find(ref_it->second.invoice_id);
                        inv_it != invoices_.end())
                    {
                        inv_it->second.pending_refund_minor = std::max<std::int64_t>(
                            0, inv_it->second.pending_refund_minor - ref_it->second.amount.minor);
                        persist_invoice = inv_it->second;
                    }
                }
            }
        }
        else if (fact.kind == payment_fact_kind::subscription_canceled)
        {
            if (const auto sub_it = subscriptions_.find(fact.subscription_id);
                sub_it != subscriptions_.end())
            {
                sub_it->second.status = subscription_status::canceled;
                persist_subscription = sub_it->second;
            }
        }
    }

    if (persist_invoice && sink_.save_invoice)
        (void)co_await sink_.save_invoice(*persist_invoice);
    if (persist_subscription && sink_.save_subscription)
        (void)co_await sink_.save_subscription(*persist_subscription);
    if (persist_refund && sink_.save_refund)
        (void)co_await sink_.save_refund(*persist_refund);
    if (persist_journal && sink_.append_journal)
        (void)co_await sink_.append_journal(*persist_journal);
    if (persist_capsule && sink_.save_capsule)
        (void)co_await sink_.save_capsule(*persist_capsule);

    if (to_publish && events_ != nullptr && capsules_ != nullptr)
    {
        if (const auto scope = saas::tenant_scope_issuer::issue_from_store(*capsules_, publish_tenant))
            (void)co_await events_->publish(*scope, std::move(*to_publish));
    }

    co_return settlement_outcome{.deduplicated = false, .applied = true};
}

auto billing_engine::reconcile_open_invoices() -> cnetmod::task<std::size_t>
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
        const auto rail = rails_->find(inv.rail_name);
        if (!rail)
            continue;
        const auto polled = co_await rail->query_status(inv.invoice_id, inv.external_payment_id);
        if (!polled || !polled->has_value())
            continue;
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

} // namespace cnetboot::billing
