module cnetboot.system.service.system_inspection_service;

import std;
import cnetboot.system.dto.inspection_dto;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.time;
import cnetboot.system.service.service_failure;

namespace cnetboot::system {

system_inspection_service::system_inspection_service(
    cnetmod::application::managed_repository<sys_menu> menus,
    cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs)
    : menus_{std::move(menus)},
      audit_logs_{std::move(audit_logs)}
{}

auto system_inspection_service::load_menus()
    -> cnetmod::task<std::expected<std::vector<sys_menu>, cnetboot::framework::error::error_code>>
{
    cnetmod::orm::query_wrapper<sys_menu> query;
    query.order_by_asc(&sys_menu::order_num).order_by_asc(&sys_menu::menu_id);
    auto result = co_await menus_.list(query);
    if (!result.ok())
        co_return std::unexpected{storage_failure("menu", result)};
    co_return std::move(result.data);
}

auto system_inspection_service::permissions()
    -> cnetmod::task<std::expected<std::vector<admin_permission>, framework::error::error_code>>
{
    auto menus = co_await load_menus();
    if (!menus)
        co_return std::unexpected{menus.error()};
    co_return to_permissions(*menus);
}

auto system_inspection_service::permission_tree()
    -> cnetmod::task<std::expected<std::vector<admin_permission_tree>, framework::error::error_code>>
{
    auto menus = co_await load_menus();
    if (!menus)
        co_return std::unexpected{menus.error()};
    co_return to_permission_tree(*menus);
}

auto system_inspection_service::audit_page(
    framework::pagination::page_request request,
    audit_filter filters) -> cnetmod::task<std::expected<audit_page_response, framework::error::error_code>>
{
    const auto& [user_id, action, resource] = filters;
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
        static_cast<std::size_t>(page.page_size),
        query);
    if (!result.ok())
        co_return std::unexpected{storage_failure("audit log", result.records)};
    co_return to_audit_page(
        cnetboot::framework::pagination::page_result<cnetboot::framework::audit_log_record>{
            .items = std::move(result.records.data),
            .total = static_cast<std::int64_t>(result.total),
            .page = static_cast<int>(result.page),
            .page_size = static_cast<int>(result.page_size),
        });
}

} // namespace cnetboot::system
