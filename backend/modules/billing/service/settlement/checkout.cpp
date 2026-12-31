module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.security.jwt;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace tx = cnetboot::framework::transaction;

} // namespace

auto billing_engine::create_subscription_checkout(
    const saas::tenant_scope& scope,
    std::string_view plan_id,
    std::string_view rail_name,
    std::string idempotency_key,
    std::string return_url) -> cnetmod::task<std::expected<checkout_result, error_code>>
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
    struct reservation
    {
        std::atomic_size_t& unresolved;
        std::atomic<checkout_phase>* slot{};
        bool uncertain{};
        ~reservation()
        {
            if (!slot)
                return;
            if (uncertain)
                ++unresolved;
            slot->store(uncertain ? checkout_phase::uncertain : checkout_phase::idle);
        }
    } pending{stats_.unresolved};
    std::optional<std::string> known_id;
    bool reconcile = false;

    {
        co_await state_.lock();
        cache_write access{*this};
        const auto plans = std::atomic_load(&plans_);
        const auto plan_it = plans->find(plan_id);
        if (plan_it == plans->end())
            co_return std::unexpected{error_code::request_not_found};
        // Amortize reclamation. Never erase a live or ambiguous checkout.
        if (checkouts_.size() >= sweep_at_)
        {
            std::erase_if(checkouts_, [](const auto& row) {
                return row.second.load() == checkout_phase::idle;
            });
            sweep_at_ = std::max<std::size_t>(64, checkouts_.size() * 2);
        }
        auto& slot = checkouts_[idem_key];
        const auto previous = slot.exchange(checkout_phase::active);
        if (previous == checkout_phase::active)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        pending.slot = &slot;
        reconcile = pending.uncertain = previous == checkout_phase::uncertain;
        if (reconcile)
            --stats_.unresolved;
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
                inv.plan_id != plan_id || inv.rail_name != rail->name() ||
                inv.status != invoice_status::open)
                co_return std::unexpected{error_code::request_idempotency_conflict};
            // A replay can recover a lost commit reply. Keep the open invoice
            // available to the reconciler without overwriting a newer webhook.
            co_await state_.lock();
            cache_write access{*this};
            invoices_.try_emplace(inv.invoice_id, inv);
            invoice_idem_.try_emplace(idem_key, inv.invoice_id);
            subscriptions_.try_emplace(inv.subscription_id, (**row).subscription);
            pending.uncertain = false;
            co_return std::move(**row);
        }
        if (known_id)
            co_return std::unexpected{error_code::system_commit_unknown};
    }
    // A bounded startup snapshot can omit an older key. Resolve it before
    // contacting the provider, without holding a lock across I/O.
    if (!known_id && sink_.checkout_invoice_id)
    {
        auto id = co_await sink_.checkout_invoice_id(idem_key.first, idem_key.second);
        if (!id && reconcile)
            co_return std::unexpected{error_code::system_commit_unknown};
        if (!id)
            co_return std::unexpected{error_code::upstream_unavailable};
        known_id = std::move(*id);
    }
    // An absent row does not prove rollback after losing a commit reply.
    if (reconcile && !known_id)
        co_return std::unexpected{error_code::system_commit_unknown};
    if (known_id)
    {
        auto loaded = co_await hydrate_invoice(*known_id);
        if (!loaded)
            co_return std::unexpected{loaded.error()};
    }
    {
        co_await state_.lock();
        cache_write access{*this};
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
            pending.uncertain = false;
            already_created = true;
        }
        else
        {
            const auto id = cnetmod::security::generate_secure_token(16);
            const auto sub_id = "sub-" + id;
            const auto inv_id = "inv-" + id;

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
        if (!previous)
            co_return std::unexpected{previous.error()};
        if (*previous)
            co_return checkout_result{invoice, sub, std::move(**previous)};
    }
    if (already_created)
    {
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        auto it = local_sessions_.find(idem_key);
        if (it == local_sessions_.end() || it->second.first != return_url)
            co_return std::unexpected{error_code::request_idempotency_conflict};
        co_return checkout_result{invoice, sub, it->second.second};
    }

    auto session = co_await rail->create_checkout(
        checkout_request{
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
        co_return std::unexpected{
            pending.uncertain ? error_code::system_commit_unknown : error_code::upstream_unavailable
        };
    }

    {
        invoice.external_payment_id = session->external_payment_id;

        auto persist_all = [&]() -> cnetmod::task<std::expected<void, std::string>> {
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
                pending.uncertain = sink_.begin_checkout ||
                    result.error() == error_code::system_commit_unknown;
                co_return std::unexpected{
                    pending.uncertain ? error_code::system_commit_unknown : result.error()
                };
            }
        }
        else if (sink_.transaction != nullptr)
        {
            tx::unit_of_work uow{*sink_.transaction};
            persisted = co_await uow.execute<void>(
                [&](tx::transaction_scope&) -> cnetmod::task<std::expected<void, std::string>> {
                    co_return co_await persist_all();
                },
                &checkout);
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

        co_await state_.lock();
        cache_write access{*this};
        subscriptions_.insert_or_assign(sub.subscription_id, sub);
        invoices_.insert_or_assign(invoice.invoice_id, invoice);
        invoice_idem_.insert_or_assign(idem_key, invoice.invoice_id);
        if (!sink_.begin_checkout)
            local_sessions_[idem_key] = {std::move(return_url), *session};
    }

    co_return checkout_result{
        .invoice = std::move(invoice),
        .subscription = std::move(sub),
        .session = std::move(*session),
    };
}

} // namespace cnetboot::billing
