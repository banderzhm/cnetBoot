export module cnetboot.billing.dto.settlement_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::billing::dto {

struct webhook_ack_response
{
    bool accepted{true};
    bool deduplicated{false};
    bool applied{false};
};

} // namespace cnetboot::billing::dto
