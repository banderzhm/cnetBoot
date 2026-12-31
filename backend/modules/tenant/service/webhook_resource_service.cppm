export module cnetboot.tenant.service.webhook_resource_service;

import std;
import cnetboot.tenant.dto.webhook_dto;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.saas.tenant_capsule;
import cnetmod.coro.task;
import cnetmod.coro.mutex;
import cnetmod.json;
import cnetboot.tenant.service.webhook_service;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::tenant {

// Serialize mutations for the same subscription across persistence and live delivery.
// Never hold a blocking mutex across a database await.
class webhook_resource_service
{
    using error_code = cnetboot::framework::error::error_code;
    using result = std::expected<saas_webhook_record, error_code>;
    std::shared_ptr<webhook_resource_store> store_;
    std::shared_ptr<webhook_dispatcher> dispatcher_;
    std::shared_ptr<cnetboot::security::secret_vault> vault_;
    std::array<cnetmod::async_mutex, 32> writers_;

    auto writer(std::string_view id) -> cnetmod::async_mutex&
    {
        return writers_[std::hash<std::string_view>{}(id) % writers_.size()];
    }

public:
    webhook_resource_service(
        std::shared_ptr<webhook_resource_store> store,
        std::shared_ptr<webhook_dispatcher> dispatcher,
        std::shared_ptr<cnetboot::security::secret_vault> vault)
        : store_{std::move(store)},
          dispatcher_{std::move(dispatcher)},
          vault_{std::move(vault)}
    {}

    auto list(std::string_view tenant, const cnetboot::framework::pagination::resource_query& query)
    {
        return store_->list(tenant, query);
    }

    auto find(std::string_view tenant, const std::string& id)
    {
        return store_->find(tenant, id);
    }

    auto subscribe(const framework::saas::tenant_scope& scope, const dto::create_webhook_request& body)
        -> cnetmod::task<std::expected<dto::create_webhook_response, error_code>>;

    auto create(saas_webhook_record entity, webhook_subscription subscription) -> cnetmod::task<result>
    {
        auto& gate = writer(entity.subscription_id);
        co_await gate.lock();
        cnetmod::async_lock_guard guard{gate, std::adopt_lock};
        auto saved = co_await store_->save(std::move(entity), true);
        if (!saved)
            co_return std::unexpected{saved.error()};
        subscription.tenant_id = saved->tenant_id;
        subscription.subscription_id = saved->subscription_id;
        co_await dispatcher_->hydrate(std::move(subscription));
        co_return saved;
    }

    template <class Merge, class Present>
    auto patch(std::string_view tenant, const std::string& id, Merge merge, Present present)
        -> cnetmod::task<result>
    {
        auto& gate = writer(id);
        co_await gate.lock();
        cnetmod::async_lock_guard guard{gate, std::adopt_lock};
        auto current = co_await store_->find(tenant, id);
        if (!current)
            co_return std::unexpected{current.error()};
        if (!*current)
            co_return std::unexpected{error_code::request_not_found};
        auto& entity = **current;
        if (auto failure = merge(entity))
            co_return std::unexpected{*failure};
        if (entity.endpoint_url.empty() || (entity.enabled != 0 && entity.enabled != 1))
            co_return std::unexpected{error_code::request_invalid_argument};
        auto events = cnetmod::json::parse<std::vector<std::string>>(entity.events_json);
        if (!events || events->empty())
            co_return std::unexpected{error_code::request_invalid_argument};
        auto saved = co_await store_->patch(
            std::move(entity),
            present.template operator()<&saas_webhook_record::endpoint_url>(),
            present.template operator()<&saas_webhook_record::events_json>(),
            present.template operator()<&saas_webhook_record::enabled>());
        if (!saved)
            co_return std::unexpected{saved.error()};
        events = cnetmod::json::parse<std::vector<std::string>>(saved->events_json);
        if (!events)
            co_return std::unexpected{error_code::system_internal_error};
        co_await dispatcher_->update_subscription(
            {.subscription_id = saved->subscription_id,
                .tenant_id = saved->tenant_id,
                .endpoint_url = saved->endpoint_url,
                .events = {events->begin(), events->end()},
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
        if (removed && *removed)
            co_await dispatcher_->remove_subscription(tenant, id);
        co_return removed;
    }
};

} // namespace cnetboot::tenant
