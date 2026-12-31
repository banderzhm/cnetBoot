module cnetboot.tenant.service.webhook_resource_store;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.mapper.webhook_mapper;

namespace cnetboot::tenant {

auto webhook_resource_store::list(std::string_view tenant_id,
    const cnetboot::framework::pagination::resource_query& q)
    -> cnetmod::task<std::expected<
        cnetboot::framework::pagination::page_result<saas_webhook_record>,
        cnetboot::framework::error::error_code>>
{
    cnetboot::framework::pagination::page_result<saas_webhook_record> page{
        .page = q.page.page,
        .page_size = q.page.page_size,
    };
    const auto offset = q.page.offset();
    co_await state_guard_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_guard_, std::adopt_lock};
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
        if (page.total >= offset && page.items.size() < static_cast<std::size_t>(page.page_size))
            page.items.push_back(row);
        ++page.total;
    }
    co_return page;
}

auto webhook_resource_store::find(std::string_view tenant_id, const std::string& id)
    -> cnetmod::task<std::expected<
        std::optional<saas_webhook_record>,
        cnetboot::framework::error::error_code>>
{
    co_await state_guard_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_guard_, std::adopt_lock};
    const auto it = rows_.find(id);
    if (it == rows_.end() || it->second.tenant_id != tenant_id)
        co_return std::optional<saas_webhook_record>{std::nullopt};
    co_return std::optional<saas_webhook_record>{it->second};
}

auto webhook_resource_store::save(saas_webhook_record entity, bool is_create)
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
    if (repository_ && !(co_await repository_->save_webhook(entity)))
        co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
    {
        co_await state_guard_.lock();
        cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
        rows_[entity.subscription_id] = entity;
    }
    co_return entity;
}

auto webhook_resource_store::patch(saas_webhook_record row, bool endpoint, bool events, bool enabled)
    -> cnetmod::task<std::expected<saas_webhook_record, framework::error::error_code>>
{
    if (repository_)
    {
        auto saved = co_await repository_->patch_webhook(row, endpoint, events, enabled);
        if (!saved) co_return std::unexpected{framework::error::error_code::system_internal_error};
        if (!*saved) co_return std::unexpected{framework::error::error_code::request_not_found};
        row = std::move(**saved);
    }
    co_await hydrate(row);
    co_return row;
}

auto webhook_resource_store::remove(std::string_view tenant_id, const std::string& id)
    -> cnetmod::task<std::expected<bool, cnetboot::framework::error::error_code>>
{
    {
        co_await state_guard_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_guard_, std::adopt_lock};
        const auto it = rows_.find(id);
        if (it == rows_.end() || it->second.tenant_id != tenant_id)
            co_return false;
    }
    if (repository_ && !(co_await repository_->remove_webhook(id)))
        co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
    co_await state_guard_.lock();
    cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
    co_return rows_.erase(id) != 0;
}

auto webhook_resource_store::hydrate(saas_webhook_record entity) -> cnetmod::task<void>
{
    co_await state_guard_.lock();
    cnetmod::async_unique_lock_guard access{state_guard_, std::adopt_lock};
    rows_[entity.subscription_id] = std::move(entity);
}

} // namespace cnetboot::tenant
