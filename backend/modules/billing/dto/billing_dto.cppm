/**
 * @brief Request and response DTOs for the billing HTTP API.
 *        Declared in a named module namespace for compile-time OpenAPI 3.1
 *        reflection and automatic RFC 9457 validation via api_router.
 */
export module cnetboot.billing.dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::billing::dto {

struct checkout_request
{
    std::optional<std::string> planId;
    std::optional<std::string> rail;
    std::optional<std::string> idempotencyKey;
    std::optional<std::string> returnUrl;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("planId", planId.value_or(""))
            .required("rail", rail.value_or(""))
            .required("idempotencyKey", idempotencyKey.value_or(""));
    }
};

struct checkout_response
{
    std::string invoiceId;
    std::string subscriptionId;
    std::string rail;
    std::string externalPaymentId;
    std::string checkoutUrl;
    std::string qrCodeUrl;
};

struct refund_request
{
    std::optional<std::string> invoiceId;
    std::optional<std::int64_t> amountMinor;
    std::optional<std::string> reason;
    std::optional<std::string> idempotencyKey;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("invoiceId", invoiceId.value_or(""))
            .required("idempotencyKey", idempotencyKey.value_or(""))
            .range("amountMinor", amountMinor.value_or(0), 1, 100'000'000'000LL);
    }
};

struct refund_response
{
    std::string refundId;
    std::string invoiceId;
    std::int64_t amountMinor{};
    std::string currency;
    std::string externalRefundId;
};

struct invoice_response
{
    std::string invoiceId;
    std::string subscriptionId;
    std::string status;
    std::int64_t amountMinor{};
    std::int64_t capturedMinor{};
    std::int64_t refundedMinor{};
    std::int64_t refundableMinor{};
    std::string currency;
    std::string rail;
};

struct webhook_ack_response
{
    bool accepted{true};
    bool deduplicated{false};
    bool applied{false};
};

} // namespace cnetboot::billing::dto
