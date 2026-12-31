export module cnetboot.billing.service.payment_rail;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
export import cnetboot.billing.domain.payment;

export namespace cnetboot::billing {

using header_table = std::map<std::string, std::string, std::less<>>;

/**
 * @brief Thin, stateless wire-protocol rail for one payment provider
 *        (e.g. alipay, wechat_pay, stripe). Holds zero subscription/billing business logic.
 */
class payment_rail
{
public:
    virtual ~payment_rail() = default;

protected:
    [[nodiscard]] static auto find_header(const header_table& headers, std::string_view target)
        -> std::string_view;

public:
    [[nodiscard]] virtual auto name() const noexcept -> std::string_view = 0;

    [[nodiscard]] virtual auto create_checkout(const checkout_request& req)
        -> cnetmod::task<std::expected<checkout_session, std::string>> = 0;

    [[nodiscard]] virtual auto create_refund(const refund_command& cmd)
        -> cnetmod::task<std::expected<refund_receipt, std::string>> = 0;

    [[nodiscard]] virtual auto verify_and_parse_webhook(
        const header_table& headers,
        std::string_view body,
        std::int64_t now_sec = 0) const
        -> std::expected<payment_fact, cnetboot::framework::error::error_code> = 0;

    [[nodiscard]] virtual auto query_status(
        std::string_view invoice_id,
        std::string_view external_payment_id)
        -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>> = 0;
};

class payment_rail_registry
{
public:
    void register_rail(std::shared_ptr<payment_rail> rail);

    [[nodiscard]] auto find(std::string_view name) const -> std::shared_ptr<payment_rail>;

    [[nodiscard]] auto names() const -> std::vector<std::string>;

private:
    using rail_table = std::map<std::string, std::shared_ptr<payment_rail>, std::less<>>;
    std::shared_ptr<const rail_table> rails_{std::make_shared<const rail_table>()};
};

} // namespace cnetboot::billing
