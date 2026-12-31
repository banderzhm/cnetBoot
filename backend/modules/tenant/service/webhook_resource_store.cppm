/**
 * @brief Tenant-isolated resource_store backing the declarative Webhook CRUD
 *        endpoint powered by cnetboot.framework.web.resource_engine.
 */
export module cnetboot.tenant.service.webhook_resource_store;

import std;
import cnetmod.coro.task;
import cnetmod.coro.mutex;
import cnetmod.json;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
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
            if (page.total >= offset && page.items.size() < static_cast<std::size_t>(page.page_size))
                page.items.push_back(row);
            ++page.total;
        }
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
        if (mapper_ && !(co_await mapper_->save_webhook(entity)))
            co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
        {
            std::unique_lock lock{mutex_};
            rows_[entity.subscription_id] = entity;
        }
        co_return entity;
    }

    auto patch(saas_webhook_record row, bool endpoint, bool events, bool enabled)
        -> cnetmod::task<std::expected<saas_webhook_record, framework::error::error_code>>
    {
        if (mapper_)
        {
            auto saved = co_await mapper_->patch_webhook(row, endpoint, events, enabled);
            if (!saved) co_return std::unexpected{framework::error::error_code::system_internal_error};
            if (!*saved) co_return std::unexpected{framework::error::error_code::request_not_found};
            row = std::move(**saved);
        }
        hydrate(row);
        co_return row;
    }

    [[nodiscard]] auto remove(std::string_view tenant_id, const std::string& id)
        -> cnetmod::task<std::expected<bool, cnetboot::framework::error::error_code>>
    {
        {
            std::shared_lock lock{mutex_};
            const auto it = rows_.find(id);
            if (it == rows_.end() || it->second.tenant_id != tenant_id)
                co_return false;
        }
        if (mapper_ && !(co_await mapper_->remove_webhook(id)))
            co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
        std::unique_lock lock{mutex_};
        co_return rows_.erase(id) != 0;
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

// Serialize mutations for the same subscription across persistence and live delivery.
// Never hold a blocking mutex across a database await.
class webhook_resource_service
{
    using error_code = cnetboot::framework::error::error_code;
    using result = std::expected<saas_webhook_record, error_code>;
    std::shared_ptr<webhook_resource_store> store_;
    std::shared_ptr<webhook_dispatcher> dispatcher_;
    std::array<cnetmod::async_mutex, 32> writers_;

    auto writer(std::string_view id) -> cnetmod::async_mutex&
    {
        return writers_[std::hash<std::string_view>{}(id) % writers_.size()];
    }

public:
    webhook_resource_service(std::shared_ptr<webhook_resource_store> store,
        std::shared_ptr<webhook_dispatcher> dispatcher)
        : store_{std::move(store)}, dispatcher_{std::move(dispatcher)} {}

    auto list(std::string_view tenant, const cnetboot::framework::pagination::resource_query& query)
    {
        return store_->list(tenant, query);
    }

    auto find(std::string_view tenant, const std::string& id)
    {
        return store_->find(tenant, id);
    }

    auto create(saas_webhook_record entity, webhook_subscription subscription) -> cnetmod::task<result>
    {
        auto& gate = writer(entity.subscription_id);
        co_await gate.lock();
        cnetmod::async_lock_guard guard{gate, std::adopt_lock};
        auto saved = co_await store_->save(std::move(entity), true);
        if (!saved) co_return std::unexpected{saved.error()};
        subscription.tenant_id = saved->tenant_id;
        subscription.subscription_id = saved->subscription_id;
        dispatcher_->hydrate(std::move(subscription));
        co_return saved;
    }

    template<class Merge, class Present>
    auto patch(std::string_view tenant, const std::string& id, Merge merge, Present present)
        -> cnetmod::task<result>
    {
        auto& gate = writer(id);
        co_await gate.lock();
        cnetmod::async_lock_guard guard{gate, std::adopt_lock};
        auto current = co_await store_->find(tenant, id);
        if (!current) co_return std::unexpected{current.error()};
        if (!*current) co_return std::unexpected{error_code::request_not_found};
        auto& entity = **current;
        if (auto failure = merge(entity)) co_return std::unexpected{*failure};
        if (entity.endpoint_url.empty() || (entity.enabled != 0 && entity.enabled != 1))
            co_return std::unexpected{error_code::request_invalid_argument};
        auto events = cnetmod::json::parse<std::vector<std::string>>(entity.events_json);
        if (!events || events->empty()) co_return std::unexpected{error_code::request_invalid_argument};
        auto saved = co_await store_->patch(std::move(entity),
            present.template operator()<&saas_webhook_record::endpoint_url>(),
            present.template operator()<&saas_webhook_record::events_json>(),
            present.template operator()<&saas_webhook_record::enabled>());
        if (!saved) co_return std::unexpected{saved.error()};
        events = cnetmod::json::parse<std::vector<std::string>>(saved->events_json);
        if (!events) co_return std::unexpected{error_code::system_internal_error};
        dispatcher_->update_subscription({
            .subscription_id = saved->subscription_id, .tenant_id = saved->tenant_id,
            .endpoint_url = saved->endpoint_url, .events = {events->begin(), events->end()},
            .enabled = saved->enabled != 0});
        co_return saved;
    }

    auto remove(std::string_view tenant, const std::string& id)
        -> cnetmod::task<std::expected<bool, error_code>>
    {
        auto& gate = writer(id);
        co_await gate.lock();
        cnetmod::async_lock_guard guard{gate, std::adopt_lock};
        auto removed = co_await store_->remove(tenant, id);
        if (removed && *removed) dispatcher_->remove_subscription(tenant, id);
        co_return removed;
    }
};

} // namespace cnetboot::tenant
