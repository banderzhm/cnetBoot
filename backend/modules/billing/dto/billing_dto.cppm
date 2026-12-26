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

} // namespace cnetboot::billing::dto
