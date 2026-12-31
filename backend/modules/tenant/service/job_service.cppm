export module cnetboot.tenant.service.job_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.dto.job_dto;

export namespace cnetboot::tenant {

class job_service
{
    std::shared_ptr<framework::saas::async_job_runner> jobs_;

public:
    explicit job_service(std::shared_ptr<framework::saas::async_job_runner> jobs)
        : jobs_{std::move(jobs)}
    {
        if (!jobs_)
            throw std::invalid_argument{"Job runner required"};
    }

    auto status(const framework::saas::tenant_scope& scope, std::string_view id)
        -> cnetmod::task<std::expected<dto::async_job_response, framework::error::error_code>>
    {
        const auto found = co_await jobs_->find(scope, id);
        if (!found)
            co_return std::unexpected{found.error()};
        co_return dto::async_job_response{
            .jobId = found->job_id,
            .kind = found->kind,
            .status = std::string{framework::saas::to_string(found->status)},
            .progressPercent = found->progress_percent,
            .resultObjectKey = found->result_object_key,
            .errorMessage = found->error_message,
        };
    }
};

} // namespace cnetboot::tenant
