module cnetboot.system.service.permission_service;

import std;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.service.service_failure;

namespace cnetboot::system {
namespace {

    [[nodiscard]] auto build_menu_level(std::int64_t parent_id,
        const std::vector<sys_menu>& source, std::set<std::int64_t>& ancestry)
        -> std::vector<menu_dto>
    {
        std::vector<const sys_menu*> children;
        for (const auto& item : source)
        {
            if (item.parent_id == parent_id && item.menu_type != "F" &&
                item.visible == 0 && item.status == 0)
                children.push_back(&item);
        }
        std::ranges::sort(children, {}, &sys_menu::order_num);

        std::vector<menu_dto> result;
        result.reserve(children.size());
        for (const auto* item : children)
        {
            if (!ancestry.insert(item->menu_id).second)
                continue;
            menu_dto node{.id = item->menu_id,
                .parent_id = item->parent_id,
                .name = item->menu_name,
                .path = item->path,
                .component = item->component,
                .permission = item->permission,
                .type = item->menu_type,
                .icon = item->icon,
                .order = item->order_num};
            node.children = build_menu_level(item->menu_id, source, ancestry);
            ancestry.erase(item->menu_id);
            result.push_back(std::move(node));
        }
        return result;
    }

} // namespace

permission_service::permission_service(std::shared_ptr<role_reader> roles,
    std::shared_ptr<menu_reader> menus,
    std::shared_ptr<department_access_reader> departments)
    : roles_{std::move(roles)}, menus_{std::move(menus)}, departments_{std::move(departments)}
{
    if (!roles_ || !menus_ || !departments_)
        throw std::invalid_argument{"authorization dependencies are required"};
}

auto permission_service::authorization(std::int64_t user_id)
    -> cnetmod::task<std::expected<authorization_dto, cnetboot::framework::error::error_code>>
{
    auto result = co_await load(user_id);
    if (!result)
        co_return std::unexpected(result.error());
    co_return std::move(result->authorization);
}

auto permission_service::load(std::int64_t user_id)
    -> cnetmod::task<std::expected<snapshot, cnetboot::framework::error::error_code>>
{
    snapshot response{.authorization = {.user_id = user_id}};
    auto role_rows = co_await roles_->find_by_user_id(user_id);
    if (!role_rows)
        co_return std::unexpected(storage_failure("roles by user", role_rows.error()));
    response.roles = std::move(*role_rows);

    std::vector<std::int64_t> role_ids;
    for (const auto& role : response.roles)
    {
        if (role.status != 0)
            continue;
        role_ids.push_back(role.role_id);
        response.authorization.roles.push_back(
            {.id = role.role_id, .name = role.role_name, .key = role.role_key});
    }
    if (role_ids.empty())
    {
        co_return response;
    }

    auto menu_rows = co_await menus_->find_by_role_ids(role_ids);
    if (!menu_rows)
        co_return std::unexpected(storage_failure("menus by roles", menu_rows.error()));

    std::set<std::string, std::less<>> permissions;
    for (const auto& menu : *menu_rows)
    {
        if (menu.status == 0 && !menu.permission.empty())
            permissions.insert(menu.permission);
    }
    response.authorization.permissions.assign(
        permissions.begin(), permissions.end());
    std::set<std::int64_t> ancestry;
    response.authorization.menus = build_menu_level(0, *menu_rows, ancestry);
    co_return response;
}

auto permission_service::visible_departments(
    const std::vector<std::int64_t>& roots,
    department_selection selection)
    -> cnetmod::task<std::expected<std::vector<std::int64_t>, cnetboot::framework::error::error_code>>
{
    if (roots.empty())
        co_return std::vector<std::int64_t>{};

    if (selection == department_selection::subtree && roots.size() != 1)
        co_return std::unexpected(integrity_failure("visible departments",
            "department tree requires one root"));
    auto ids = co_await departments_->visible_departments(roots, selection);
    if (!ids) co_return std::unexpected(storage_failure("visible departments", ids.error()));
    co_return std::move(*ids);
}

auto permission_service::principal(
    std::int64_t user_id, std::int64_t department_id)
    -> cnetmod::task<std::expected<principal_authorization, cnetboot::framework::error::error_code>>
{
    auto result = co_await load(user_id);
    if (!result)
        co_return std::unexpected(result.error());

    cnetmod::orm::data_permission_scope scope{
        .include_owner = true,
        .owner_id = user_id,
    };
    std::vector<std::int64_t> custom_role_ids;
    bool own_department = false;
    bool department_tree = false;
    for (const auto& role : result->roles)
    {
        if (role.status != 0 || role.deleted != 0)
            continue;
        if (role.data_scope < static_cast<int>(role_data_scope::all) ||
            role.data_scope > static_cast<int>(role_data_scope::self))
            co_return std::unexpected(integrity_failure("principal", "invalid role data scope"));
        if (role.role_key == "admin" ||
            role.data_scope == static_cast<int>(role_data_scope::all))
        {
            scope.unrestricted = true;
            continue;
        }
        switch (static_cast<role_data_scope>(role.data_scope))
        {
        case role_data_scope::custom:
            custom_role_ids.push_back(role.role_id);
            break;
        case role_data_scope::department:
            own_department = true;
            break;
        case role_data_scope::department_tree:
            department_tree = true;
            break;
        case role_data_scope::self:
            break;
        default:
            co_return std::unexpected(integrity_failure("principal", "invalid role data scope"));
        }
    }

    if (!scope.unrestricted)
    {
        std::vector<std::int64_t> roots;
        if (!custom_role_ids.empty())
        {
            auto assigned = co_await departments_->assigned_departments(custom_role_ids);
            if (!assigned)
                co_return std::unexpected(storage_failure("role departments", assigned.error()));
            roots = std::move(*assigned);
        }
        if (own_department && department_id > 0)
            roots.push_back(department_id);
        if (!roots.empty())
        {
            auto visible = co_await visible_departments(
                roots, department_selection::exact);
            if (!visible)
                co_return std::unexpected(visible.error());
            scope.partition_ids = std::move(*visible);
        }
        if (department_tree && department_id > 0)
        {
            auto visible = co_await visible_departments(
                {department_id}, department_selection::subtree);
            if (!visible)
                co_return std::unexpected(visible.error());
            scope.partition_ids.insert(scope.partition_ids.end(),
                visible->begin(), visible->end());
        }
        std::ranges::sort(scope.partition_ids);
        const auto unique = std::ranges::unique(scope.partition_ids);
        scope.partition_ids.erase(unique.begin(), unique.end());
    }
    co_return principal_authorization{
        .authorization = std::move(result->authorization),
        .data_permission = std::move(scope),
    };
}

} // namespace cnetboot::system
