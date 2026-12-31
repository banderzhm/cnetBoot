module cnetboot.billing.service.settlement_engine;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
auto billing_engine::reconcile_open_invoices(std::stop_token stop) -> cnetmod::task<std::size_t>
{
    std::vector<invoice_record> open_list;
    {
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        for (const auto& [_, inv] : invoices_)
            if (inv.status == invoice_status::open)
                open_list.push_back(inv);
    }

    std::size_t reconciled = 0;
    for (const auto& inv : open_list)
    {
        if (stop.stop_requested())
            break;
        const auto rail = rails_->find(inv.rail_name);
        if (!rail)
            continue;
        const auto polled = co_await rail->query_status(inv.invoice_id, inv.external_payment_id);
        if (!polled || !polled->has_value())
            continue;
        if (stop.stop_requested())
            break;
        const auto settled = co_await ingest_fact(**polled);
        if (settled && settled->applied)
            ++reconciled;
    }
    co_return reconciled;
}

} // namespace cnetboot::billing
