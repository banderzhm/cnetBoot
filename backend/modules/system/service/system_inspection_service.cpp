module cnetboot.system.service.system_inspection_service;

import std;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
import cnetboot.system.service.failure;

namespace cnetboot::system {

auto audit_created_at(const cnetboot::framework::audit_log_record& value) -> std::string
{
    const auto seconds = cnetmod::database::unix_seconds_from_datetime(value.created_at).value_or(0);
    return cnetboot::framework::iso8601_utc(seconds);
}

system_inspection_service::system_inspection_service(
    cnetmod::application::managed_repository<sys_menu> menus,
    cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs)
    : menus_{std::move(menus)}, audit_logs_{std::move(audit_logs)}
{
}

auto system_inspection_service::permissions()
    -> cnetmod::task<std::expected<std::vector<sys_menu>, cnetboot::framework::error::error_code>>
{
    cnetmod::orm::query_wrapper<sys_menu> query;
    query.order_by_asc(&sys_menu::order_num).order_by_asc(&sys_menu::menu_id);
    auto result = co_await menus_.list(query);
    if (!result.ok())
        co_return std::unexpected{storage_failure("menu", result)};
    co_return std::move(result.data);
}

auto system_inspection_service::audit_page(
    cnetboot::framework::pagination::page_request request,
    std::optional<std::int64_t> user_id, std::string_view action,
    std::string_view resource)
    -> cnetmod::task<std::expected<
        cnetboot::framework::pagination::page_result<cnetboot::framework::audit_log_record>,
        cnetboot::framework::error::error_code>>
{
    const auto page = cnetboot::framework::pagination::normalize(request);
    cnetmod::orm::query_wrapper<cnetboot::framework::audit_log_record> query;
    if (user_id)
        query.eq(&cnetboot::framework::audit_log_record::actor_user_id, *user_id);
    if (!action.empty())
        query.like(&cnetboot::framework::audit_log_record::action_name, action);
    if (!resource.empty())
        query.like(&cnetboot::framework::audit_log_record::resource_name, resource);
    query.order_by_desc(&cnetboot::framework::audit_log_record::created_at)
        .order_by_desc(&cnetboot::framework::audit_log_record::id);

    auto result = co_await audit_logs_.page(
        static_cast<std::size_t>(page.page),
        static_cast<std::size_t>(page.page_size), query);
    if (!result.ok())
        co_return std::unexpected{storage_failure("audit log", result.records)};
    co_return cnetboot::framework::pagination::page_result<cnetboot::framework::audit_log_record>{
        .items = std::move(result.records.data),
        .total = static_cast<std::int64_t>(result.total),
        .page = static_cast<int>(result.page),
        .page_size = static_cast<int>(result.page_size),
    };
}

} // namespace cnetboot::system
