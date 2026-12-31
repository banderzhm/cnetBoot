export module cnetboot.billing.dto.invoice_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::billing::dto {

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

} // namespace cnetboot::billing::dto
