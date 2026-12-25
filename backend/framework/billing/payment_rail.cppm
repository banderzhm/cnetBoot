
export module cnetboot.framework.billing.payment_rail;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.billing.money_ledger;

export namespace cnetboot::framework::billing {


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


using header_table = std::map<std::string, std::string, std::less<>>;


/**
 * @brief Thin, stateless wire-protocol rail for one payment provider
 *        (e.g. alipay, wechat_pay, stripe). Holds zero subscription/billing business logic.
 */
class payment_rail
{
public:
    virtual ~payment_rail() = default;

    [[nodiscard]] virtual auto name() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto create_checkout(const checkout_request& req)
        -> cnetmod::task<std::expected<checkout_session, std::string>> = 0;

    [[nodiscard]] virtual auto create_refund(const refund_command& cmd)
        -> cnetmod::task<std::expected<refund_receipt, std::string>> = 0;

    [[nodiscard]] virtual auto verify_and_parse_webhook(
        const header_table& headers, std::string_view body,
        std::int64_t now_sec = 0) const
        -> std::expected<payment_fact, cnetboot::framework::error::error_code> = 0;

    [[nodiscard]] virtual auto query_status(std::string_view invoice_id,
        std::string_view external_payment_id)
        -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>> = 0;
};


class payment_rail_registry
{
public:
    void register_rail(std::shared_ptr<payment_rail> rail);

    [[nodiscard]] auto find(std::string_view name) const
        -> std::shared_ptr<payment_rail>;

    [[nodiscard]] auto names() const -> std::vector<std::string>;

private:
    mutable std::shared_mutex mutex_;
    std::map<std::string, std::shared_ptr<payment_rail>, std::less<>> rails_;
};

} // namespace cnetboot::framework::billing
