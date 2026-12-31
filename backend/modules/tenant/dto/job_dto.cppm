export module cnetboot.tenant.dto.job_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct async_job_response
{
    std::string jobId;
    std::string kind;
    std::string status;
    int progressPercent{};
    std::string resultObjectKey;
    std::string errorMessage;
};

} // namespace cnetboot::tenant::dto
