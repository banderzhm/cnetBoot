module cnetboot.tenant.mapper.tenant_mapper;

import std;
import cnetmod.application;
import cnetmod.orm;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

namespace cnetboot::tenant {

tenant_mapper::tenant_mapper(
    cnetmod::application::managed_repository<saas_api_key_record> api_keys,
    cnetmod::application::managed_repository<saas_webhook_record> webhooks,
    cnetmod::application::managed_repository<saas_workspace_invite_record> invites) noexcept
    : api_keys_{std::move(api_keys)},
      webhooks_{std::move(webhooks)},
      invites_{std::move(invites)}
{}

auto tenant_mapper::save_api_key(const saas_api_key_record& row)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto entity = row;
    const auto res = co_await api_keys_.save_or_update(entity);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto tenant_mapper::remove_webhook(std::string id) -> cnetmod::task<std::expected<void, std::string>>
{
    const auto res = co_await webhooks_.remove_by_id(cnetmod::orm::param_value::from_string(std::move(id)));
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

// Update only the requested columns. Never upsert on PATCH, including after a concurrent delete.
auto tenant_mapper::patch_webhook(const saas_webhook_record& row, bool endpoint, bool events, bool enabled)
    -> cnetmod::task<std::expected<std::optional<saas_webhook_record>, std::string>>
{
    using record = saas_webhook_record;
    if (endpoint || events || enabled)
    {
        cnetmod::orm::update_wrapper<record> update;
        if (endpoint)
            update.set(&record::endpoint_url, row.endpoint_url);
        if (events)
            update.set(&record::events_json, row.events_json);
        if (enabled)
            update.set(&record::enabled, row.enabled);
        update.eq(&record::subscription_id, row.subscription_id).eq(&record::tenant_id, row.tenant_id);
        const auto result = co_await webhooks_.update(update);
        if (!result.ok())
            co_return std::unexpected{result.error_msg};
    }
    cnetmod::orm::query_wrapper<record> query;
    query.eq(&record::subscription_id, row.subscription_id).eq(&record::tenant_id, row.tenant_id);
    auto current = co_await webhooks_.list(query);
    if (!current.ok())
        co_return std::unexpected{current.error_msg};
    if (current.data.empty())
        co_return std::optional<record>{};
    co_return std::optional<record>{std::move(current.data.front())};
}

auto tenant_mapper::save_webhook(const saas_webhook_record& row)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto entity = row;
    const auto res = co_await webhooks_.save_or_update(entity);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto tenant_mapper::save_invite(const saas_workspace_invite_record& row)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto entity = row;
    const auto res = co_await invites_.save_or_update(entity);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto tenant_mapper::list_api_keys()
    -> cnetmod::task<std::expected<std::vector<saas_api_key_record>, std::string>>
{
    auto res = co_await api_keys_.list();
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return std::move(res.data);
}

auto tenant_mapper::list_webhooks()
    -> cnetmod::task<std::expected<std::vector<saas_webhook_record>, std::string>>
{
    auto res = co_await webhooks_.list();
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return std::move(res.data);
}

auto tenant_mapper::list_invites()
    -> cnetmod::task<std::expected<std::vector<saas_workspace_invite_record>, std::string>>
{
    auto res = co_await invites_.list();
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return std::move(res.data);
}

} // namespace cnetboot::tenant
