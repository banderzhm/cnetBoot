
export module cnetboot.framework.billing.payment_rails;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.billing.money_ledger;
import cnetboot.framework.billing.payment_rail;

export namespace cnetboot::framework::billing {


struct stripe_rail_config
{
    std::string webhook_secret;
    std::string checkout_base_url{"https://checkout.stripe.com/pay"};
    std::int64_t tolerance_seconds{300};
};


struct alipay_rail_config
{
    std::string app_id;
    std::string alipay_public_key_pem;
    std::string gateway_url{"https://openapi.alipay.com/gateway.do"};
};


struct wechat_pay_v3_config
{
    std::string mch_id;
    std::string api_v3_key; ///< Must be 32 bytes for AEAD_AES_256_GCM.
    std::string native_pay_prefix{"weixin://wxpay/bizpayurl?pr="};
};


/// Cryptographic signing/encryption helpers (also used for deterministic tests).
[[nodiscard]] auto sign_stripe_webhook(std::string_view webhook_secret,
    std::int64_t timestamp_sec, std::string_view payload) -> std::string;

[[nodiscard]] auto sign_alipay_rsa2(std::string_view private_key_pem,
    std::string_view content) -> std::expected<std::string, std::string>;

[[nodiscard]] auto encrypt_wechat_v3_resource(std::string_view api_v3_key,
    std::string_view nonce_12, std::string_view associated_data,
    std::string_view plaintext) -> std::expected<std::string, std::string>;


class stripe_payment_rail final : public payment_rail
{
public:
    explicit stripe_payment_rail(stripe_rail_config config) noexcept;

    [[nodiscard]] auto name() const noexcept -> std::string_view override { return "stripe"; }

    [[nodiscard]] auto create_checkout(const checkout_request& req)
        -> cnetmod::task<std::expected<checkout_session, std::string>> override;

    [[nodiscard]] auto create_refund(const refund_command& cmd)
        -> cnetmod::task<std::expected<refund_receipt, std::string>> override;

    [[nodiscard]] auto verify_and_parse_webhook(const header_table& headers,
        std::string_view body, std::int64_t now_sec = 0) const
        -> std::expected<payment_fact, cnetboot::framework::error::error_code> override;

    [[nodiscard]] auto query_status(std::string_view invoice_id,
        std::string_view external_payment_id)
        -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>> override;

private:
    stripe_rail_config config_;
    std::atomic<std::uint64_t> sequence_{0};
};


class alipay_payment_rail final : public payment_rail
{
public:
    explicit alipay_payment_rail(alipay_rail_config config) noexcept;

    [[nodiscard]] auto name() const noexcept -> std::string_view override { return "alipay"; }

    [[nodiscard]] auto create_checkout(const checkout_request& req)
        -> cnetmod::task<std::expected<checkout_session, std::string>> override;

    [[nodiscard]] auto create_refund(const refund_command& cmd)
        -> cnetmod::task<std::expected<refund_receipt, std::string>> override;

    [[nodiscard]] auto verify_and_parse_webhook(const header_table& headers,
        std::string_view body, std::int64_t now_sec = 0) const
        -> std::expected<payment_fact, cnetboot::framework::error::error_code> override;

    [[nodiscard]] auto query_status(std::string_view invoice_id,
        std::string_view external_payment_id)
        -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>> override;

private:
    alipay_rail_config config_;
    std::atomic<std::uint64_t> sequence_{0};
};


class wechat_pay_v3_rail final : public payment_rail
{
public:
    explicit wechat_pay_v3_rail(wechat_pay_v3_config config) noexcept;

    [[nodiscard]] auto name() const noexcept -> std::string_view override { return "wechat_pay"; }

    [[nodiscard]] auto create_checkout(const checkout_request& req)
        -> cnetmod::task<std::expected<checkout_session, std::string>> override;

    [[nodiscard]] auto create_refund(const refund_command& cmd)
        -> cnetmod::task<std::expected<refund_receipt, std::string>> override;

    [[nodiscard]] auto verify_and_parse_webhook(const header_table& headers,
        std::string_view body, std::int64_t now_sec = 0) const
        -> std::expected<payment_fact, cnetboot::framework::error::error_code> override;

    [[nodiscard]] auto query_status(std::string_view invoice_id,
        std::string_view external_payment_id)
        -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>> override;

private:
    wechat_pay_v3_config config_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::framework::billing
