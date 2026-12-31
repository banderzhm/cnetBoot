export module cnetboot.billing.dto.checkout_dto;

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

} // namespace cnetboot::billing::dto
