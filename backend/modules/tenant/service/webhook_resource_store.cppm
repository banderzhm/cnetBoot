/**
 * @brief Tenant-isolated resource_store backing the declarative Webhook CRUD
 *        endpoint powered by cnetboot.framework.web.resource_engine.
 */
export module cnetboot.tenant.service.webhook_resource_store;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.mapper.webhook_mapper;

export namespace cnetboot::tenant {

class webhook_resource_store
{
public:
    explicit webhook_resource_store(std::shared_ptr<webhook_mapper> repository = {}) noexcept
        : repository_{std::move(repository)}
    {
    }

    [[nodiscard]] auto list(std::string_view tenant_id,
        const cnetboot::framework::pagination::resource_query& q)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<saas_webhook_record>,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto find(std::string_view tenant_id, const std::string& id)
        -> cnetmod::task<std::expected<
            std::optional<saas_webhook_record>,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto save(saas_webhook_record entity, bool is_create)
        -> cnetmod::task<std::expected<
            saas_webhook_record,
            cnetboot::framework::error::error_code>>;

    auto patch(saas_webhook_record row, bool endpoint, bool events, bool enabled)
        -> cnetmod::task<std::expected<saas_webhook_record, framework::error::error_code>>;

    [[nodiscard]] auto remove(std::string_view tenant_id, const std::string& id)
        -> cnetmod::task<std::expected<bool, cnetboot::framework::error::error_code>>;

    auto hydrate(saas_webhook_record entity) -> cnetmod::task<void>;

private:
    std::shared_ptr<webhook_mapper> repository_;
    mutable cnetmod::async_shared_mutex state_guard_;
    std::map<std::string, saas_webhook_record, std::less<>> rows_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::tenant
