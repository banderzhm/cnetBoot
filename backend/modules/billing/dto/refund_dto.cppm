export module cnetboot.billing.dto.refund_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::billing::dto {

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

} // namespace cnetboot::billing::dto
