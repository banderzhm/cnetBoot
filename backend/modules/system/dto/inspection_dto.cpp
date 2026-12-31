module cnetboot.system.dto.inspection_dto;

import std;
import cnetmod.orm;
import cnetboot.framework.time;
import cnetboot.framework.audit.record;
import cnetboot.framework.pagination;
import cnetboot.system.domain.sys_menu;

namespace cnetboot::system {
namespace {

auto audit_created_at(const cnetboot::framework::audit_log_record& value) -> std::string
{
    const auto seconds = cnetmod::database::unix_seconds_from_datetime(value.created_at).value_or(0);
    return cnetboot::framework::iso8601_utc(seconds);
}

[[nodiscard]] auto menu_kind(std::string_view raw) -> std::string
{
    if (raw == "M")
        return "directory";
    if (raw == "C")
        return "menu";
    return "button";
}

template <class T>
auto project_permission(const sys_menu& value) -> T
{
    return {
        .id = value.menu_id,
        .parent_id = value.parent_id,
        .name = value.menu_name,
        .type = menu_kind(value.menu_type),
        .code = value.permission,
        .route_path = value.path,
        .component = value.component,
        .icon = value.icon,
        .sort = value.order_num,
        .visible = value.visible == 0 ? 1 : 0,
        .status = value.status == 0 ? "active" : "disabled",
    };
}

} // namespace

auto to_permissions(const std::vector<sys_menu>& menus) -> std::vector<admin_permission>
{
    std::vector<admin_permission> items;
    items.reserve(menus.size());
    for (const auto& menu : menus)
        items.push_back(project_permission<admin_permission>(menu));
    return items;
}

auto to_permission_tree(const std::vector<sys_menu>& menus) -> std::vector<admin_permission_tree>
{
    std::unordered_map<std::int64_t, std::vector<const sys_menu*>> children;
    for (const auto& menu : menus)
        children[menu.parent_id].push_back(&menu);

    std::unordered_set<std::int64_t> visited{0};
    const auto build = [&](auto&& self, std::int64_t parent) -> std::vector<admin_permission_tree> {
        std::vector<admin_permission_tree> nodes;
        const auto it = children.find(parent);
        if (it == children.end())
            return nodes;
        nodes.reserve(it->second.size());
        for (const auto* menu : it->second)
        {
            if (!visited.insert(menu->menu_id).second)
                continue;
            auto node = project_permission<admin_permission_tree>(*menu);
            node.children = self(self, menu->menu_id);
            nodes.push_back(std::move(node));
        }
        return nodes;
    };
    return build(build, 0);
}

auto to_audit_page(const framework::pagination::page_result<framework::audit_log_record>& result)
    -> audit_page_response
{
    audit_page_response out{.total = result.total, .page = result.page, .page_size = result.page_size};
    out.items.reserve(result.items.size());
    for (const auto& row : result.items)
    {
        out.items.push_back(
            audit_record_item{
                .id = static_cast<std::int64_t>(row.id),
                .actor_user_id = static_cast<std::int64_t>(row.actor_user_id),
                .actor_username = row.actor_username,
                .action_name = row.action_name,
                .resource_name = row.resource_name,
                .status_code = row.status_code,
                .client_ip = row.source_ip,
                .user_agent = row.user_agent,
                .request_id = row.request_id,
                .method = row.request_method,
                .path = row.request_path,
                .detail = row.detail,
                .created_at = audit_created_at(row),
            });
    }
    return out;
}

} // namespace cnetboot::system
