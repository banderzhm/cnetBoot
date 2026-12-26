/**
 * @brief Tenant-isolated resource_store backing the declarative Webhook CRUD
 *        endpoint powered by cnetboot.framework.web.resource_engine.
 */
export module cnetboot.tenant.service.webhook_resource_store;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
import cnetboot.framework.web.resource_firewall;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.mapper;

export namespace cnetboot::tenant {

class webhook_resource_store
{
public:
    explicit webhook_resource_store(std::shared_ptr<tenant_mapper> mapper = {}) noexcept
        : mapper_{std::move(mapper)}
    {
    }

    [[nodiscard]] auto list(std::string_view tenant_id,
        const cnetboot::framework::web::resource_query& q)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<saas_webhook_record>,
            cnetboot::framework::error::error_code>>
    {
        cnetboot::framework::pagination::page_result<saas_webhook_record> page{
            .page = q.page.page,
            .page_size = q.page.page_size,
        };
        std::shared_lock lock{mutex_};
        for (const auto& [_, row] : rows_)
        {
            if (row.tenant_id != tenant_id)
                continue;
            if (const auto it = q.filters.find("enabled"); it != q.filters.end())
            {
                const int want = (it->second == "1" || it->second == "true") ? 1 : 0;
                if (row.enabled != want)
                    continue;
            }
            page.items.push_back(row);
        }
        page.total = static_cast<std::int64_t>(page.items.size());
        co_return page;
    }

    [[nodiscard]] auto find(std::string_view tenant_id, const std::string& id)
        -> cnetmod::task<std::expected<
            std::optional<saas_webhook_record>,
            cnetboot::framework::error::error_code>>
    {
        std::shared_lock lock{mutex_};
        const auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant_id)
            co_return std::optional<saas_webhook_record>{std::nullopt};
        co_return std::optional<saas_webhook_record>{it->second};
    }

    [[nodiscard]] auto save(saas_webhook_record entity, bool is_create)
        -> cnetmod::task<std::expected<
            saas_webhook_record,
            cnetboot::framework::error::error_code>>
    {
        if (is_create)
        {
            if (entity.subscription_id.empty())
            {
                const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
                entity.subscription_id = std::format("whsub-{}-{}", entity.tenant_id, seq);
            }
            if (entity.created_at == 0)
                entity.created_at = cnetboot::framework::now_ms();
        }
        {
            std::unique_lock lock{mutex_};
            rows_[entity.subscription_id] = entity;
        }
        if (mapper_)
            (void)co_await mapper_->save_webhook(entity);
        co_return entity;
    }

    [[nodiscard]] auto remove(std::string_view tenant_id, const std::string& id)
        -> cnetmod::task<std::expected<bool, cnetboot::framework::error::error_code>>
    {
        std::unique_lock lock{mutex_};
        const auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant_id)
            co_return false;
        rows_.erase(it);
        co_return true;
    }

    void hydrate(saas_webhook_record entity)
    {
        std::unique_lock lock{mutex_};
        rows_[entity.subscription_id] = std::move(entity);
    }

private:
    std::shared_ptr<tenant_mapper> mapper_;
    mutable std::shared_mutex mutex_;
    std::map<std::string, saas_webhook_record, std::less<>> rows_;
    std::atomic<std::uint64_t> sequence_{0};
};

} // namespace cnetboot::tenant
