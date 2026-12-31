module cnetboot.tenant.mapper;

import std;
import cnetmod.application;
import cnetmod.orm;
import cnetmod.coro.task;
import cnetboot.tenant.domain.records;

namespace cnetboot::tenant {

tenant_mapper::tenant_mapper(
    cnetmod::application::managed_repository<saas_api_key_record> api_keys,
    cnetmod::application::managed_repository<saas_webhook_record> webhooks,
    cnetmod::application::managed_repository<saas_workspace_invite_record> invites) noexcept
    : api_keys_{std::move(api_keys)},
      webhooks_{std::move(webhooks)},
      invites_{std::move(invites)}
{
}

auto tenant_mapper::save_api_key(const saas_api_key_record& row)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto entity = row;
    const auto res = co_await api_keys_.save_or_update(entity);
    if (!res.ok())
        co_return std::unexpected{res.error_msg};
    co_return {};
}

auto tenant_mapper::remove_webhook(std::string id)
    -> cnetmod::task<std::expected<void, std::string>>
{
    const auto res = co_await webhooks_.remove_by_id(cnetmod::orm::param_value::from_string(std::move(id)));
    if (!res.ok()) co_return std::unexpected{res.error_msg};
    co_return {};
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
