export module cnetboot.billing.domain.payment;

import std;
import cnetboot.billing.domain.money_ledger;

export namespace cnetboot::billing {

enum class payment_fact_kind
{
    payment_succeeded,
    payment_failed,
    refund_succeeded,
    refund_failed,
    subscription_renewed,
    subscription_canceled,
    dispute_opened,
};

[[nodiscard]] constexpr auto to_string(payment_fact_kind k) noexcept -> std::string_view
{
    switch (k)
    {
        case payment_fact_kind::payment_succeeded:
            return "payment_succeeded";
        case payment_fact_kind::payment_failed:
            return "payment_failed";
        case payment_fact_kind::refund_succeeded:
            return "refund_succeeded";
        case payment_fact_kind::refund_failed:
            return "refund_failed";
        case payment_fact_kind::subscription_renewed:
            return "subscription_renewed";
        case payment_fact_kind::subscription_canceled:
            return "subscription_canceled";
        case payment_fact_kind::dispute_opened:
            return "dispute_opened";
    }
    return "unknown";
}

/// Normalized, gateway-agnostic fact produced by both webhooks (push) and reconcilers (pull).
struct payment_fact
{
    std::string rail_name;
    std::string provider_event_id;
    payment_fact_kind kind{payment_fact_kind::payment_succeeded};
    std::string invoice_id;
    std::string refund_id;
    std::string subscription_id;
    std::string external_payment_id;
    std::string external_refund_id;
    money amount;
    std::int64_t occurred_at_ms{};

    [[nodiscard]] constexpr auto is_refund() const noexcept -> bool
    {
        return kind == payment_fact_kind::refund_succeeded || kind == payment_fact_kind::refund_failed;
    }
};

struct checkout_request
{
    std::string invoice_id;
    std::string tenant_id;
    std::string description;
    money amount;
    std::string return_url;
    std::string notify_url;
    std::string idempotency_key;
};

struct checkout_session
{
    std::string rail_name;
    std::string external_payment_id;
    std::string checkout_url;
    std::string qr_code_url;
    std::string client_secret;
};

struct refund_command
{
    std::string refund_id;
    std::string invoice_id;
    std::string external_payment_id;
    money amount;
    std::string reason;
    std::string idempotency_key;
};

struct refund_receipt
{
    std::string external_refund_id;
    bool settled_immediately{false};
};

} // namespace cnetboot::billing
