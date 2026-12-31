export module cnetboot.tenant.dto.tenant_control_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct tenant_action_request
{
    std::optional<std::string> reason;
};

struct tenant_suspend_response
{
    std::string tenantId;
    bool suspended{true};
};

struct tenant_export_response
{
    std::string tenantId;
    std::uint64_t recordCount{};
    std::string objectKey;
    std::uint64_t sizeBytes{};
};

} // namespace cnetboot::tenant::dto
