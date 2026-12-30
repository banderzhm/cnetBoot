
export module cnetboot.billing.domain.money_ledger;

import std;

export namespace cnetboot::billing {


/// Integer minor-unit monetary value (e.g. CNY fen, USD cents). Never uses floating point.
struct money
{
    std::int64_t minor{0};
    std::string currency{"CNY"};

    auto operator==(const money&) const -> bool = default;
};


struct journal_entry
{
    std::string journal_id;
    std::string tenant_id;
    std::string debit_account;
    std::string credit_account;
    money amount;
    std::string reference;
    std::int64_t created_at_ms{};
};


/**
 * @brief Immutable double-entry financial ledger preserving global debit==credit balance.
 */
class billing_ledger
{
public:
    [[nodiscard]] auto post(std::string tenant_id, std::string debit_account,
        std::string credit_account, money amount, std::string reference)
        -> std::expected<journal_entry, std::string>;

    [[nodiscard]] auto account_balance(std::string_view account,
        std::string_view currency) const -> std::int64_t;

    void trim_history(std::size_t limit);
    [[nodiscard]] auto entries() const -> std::vector<journal_entry>;

    /// Verifies sum(all account balances) == 0 for the given currency.
    [[nodiscard]] auto is_balanced(std::string_view currency) const -> bool;

private:
    mutable std::shared_mutex mutex_;
    std::vector<journal_entry> entries_;
    std::map<std::pair<std::string, std::string>, std::int64_t, std::less<>> balances_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::billing
