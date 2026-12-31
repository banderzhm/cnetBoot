export module cnetboot.tenant.service.tenant_lifecycle_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.tenant.dto.tenant_control_dto;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.time;

export namespace cnetboot::tenant {

class tenant_lifecycle_service
{
    using scope_type = framework::saas::tenant_scope;
    std::shared_ptr<framework::saas::tenant_lifecycle_coordinator> lifecycle_;
    std::shared_ptr<framework::storage::object_storage> store_;

public:
    explicit tenant_lifecycle_service(
        std::shared_ptr<framework::saas::tenant_lifecycle_coordinator> lifecycle,
        std::shared_ptr<framework::storage::object_storage> store)
        : lifecycle_{std::move(lifecycle)},
          store_{std::move(store)}
    {
        if (!lifecycle_ || !store_)
            throw std::invalid_argument{"lifecycle and archive storage required"};
    }

    auto suspend(const scope_type& scope, const dto::tenant_action_request& = {}) const
        -> cnetmod::task<std::expected<dto::tenant_suspend_response, framework::error::error_code>>
    {
        const auto result = co_await lifecycle_->suspend(scope);
        if (!result)
            co_return std::unexpected{result.error()};
        co_return dto::tenant_suspend_response{
            .tenantId = std::string{scope.tenant_id()},
            .suspended = true
        };
    }

    auto export_archive(const scope_type& scope, const dto::tenant_action_request& = {}) const
        -> cnetmod::task<std::expected<dto::tenant_export_response, framework::error::error_code>>
    {
        const auto key = std::format(
            "exports/tenant-{}-{}.ndjson",
            scope.tenant_id(),
            cnetboot::framework::now_ms());
        const auto summary = co_await lifecycle_->export_to_storage(scope, *store_, key);
        if (!summary)
            co_return std::unexpected{summary.error()};
        co_return dto::tenant_export_response{
            .tenantId = std::string{scope.tenant_id()},
            .recordCount = static_cast<std::uint64_t>(summary->record_count),
            .objectKey = summary->artifact.key,
            .sizeBytes = summary->artifact.size_bytes,
        };
    }
};

} // namespace cnetboot::tenant
