
module cnetboot.billing.domain.money_ledger;

import std;
import cnetboot.framework.time;

namespace cnetboot::billing {
namespace {

using cnetboot::framework::now_ms;

} // namespace

auto billing_ledger::post(std::string tenant_id, std::string debit_account,
    std::string credit_account, money amount, std::string reference)
    -> std::expected<journal_entry, std::string>
{
    if (tenant_id.empty() || debit_account.empty() || credit_account.empty())
        return std::unexpected{"tenant_id and accounts must not be empty"};
    if (debit_account == credit_account)
        return std::unexpected{"debit and credit accounts must differ"};
    if (amount.minor <= 0 || amount.currency.size() != 3)
        return std::unexpected{"amount.minor must be positive with 3-letter ISO currency"};

    journal_entry entry{
        .journal_id = std::format("jrn-{}-{}", tenant_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .tenant_id = std::move(tenant_id),
        .debit_account = std::move(debit_account),
        .credit_account = std::move(credit_account),
        .amount = std::move(amount),
        .reference = std::move(reference),
        .created_at_ms = now_ms(),
    };

    std::unique_lock lock{mutex_};
    balances_[std::pair{entry.debit_account, entry.amount.currency}] += entry.amount.minor;
    balances_[std::pair{entry.credit_account, entry.amount.currency}] -= entry.amount.minor;
    entries_.push_back(entry);
    return entry;
}

auto billing_ledger::account_balance(std::string_view account,
    std::string_view currency) const -> std::int64_t
{
    std::shared_lock lock{mutex_};
    const auto it = balances_.find(std::pair{std::string{account}, std::string{currency}});
    return it != balances_.end() ? it->second : 0;
}

void billing_ledger::trim_history(std::size_t limit)
{
    std::unique_lock lock{mutex_};
    if (entries_.size() > limit)
        entries_.erase(entries_.begin(), entries_.end() - static_cast<std::ptrdiff_t>(limit));
}

auto billing_ledger::entries() const -> std::vector<journal_entry>
{
    std::shared_lock lock{mutex_};
    return entries_;
}

auto billing_ledger::is_balanced(std::string_view currency) const -> bool
{
    std::shared_lock lock{mutex_};
    std::int64_t total = 0;
    for (const auto& [key, value] : balances_)
        if (key.second == currency)
            total += value;
    return total == 0;
}

} // namespace cnetboot::billing
