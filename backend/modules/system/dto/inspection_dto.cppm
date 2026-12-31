module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.system.dto.inspection_dto;

import std;
import cnetmod.json;
import cnetboot.framework.audit.record;
import cnetboot.framework.pagination;
import cnetboot.system.domain.sys_menu;

export namespace cnetboot::system {

struct admin_permission
{
    std::int64_t id{};
    std::int64_t parent_id{};
    std::string name;
    std::string type;
    std::string code;
    std::string route_path;
    std::string component;
    std::string icon;
    int sort{};
    int visible{};
    std::string status;
};

struct admin_permission_tree
{
    std::int64_t id{};
    std::int64_t parent_id{};
    std::string name;
    std::string type;
    std::string code;
    std::string route_path;
    std::string component;
    std::string icon;
    int sort{};
    int visible{};
    std::string status;
    std::vector<admin_permission_tree> children;
};

struct audit_filter
{
    std::optional<std::int64_t> user_id;
    std::string action;
    std::string resource;
};

struct audit_record_item
{
    std::int64_t id{};
    std::int64_t actor_user_id{};
    std::string actor_username;
    std::string action_name;
    std::string resource_name;
    int status_code{};
    std::string client_ip;
    std::string user_agent;
    std::string request_id;
    std::string method;
    std::string path;
    std::string detail;
    std::string created_at;
};

struct audit_page_response
{
    std::vector<audit_record_item> items;
    std::int64_t total{};
    int page{};
    int page_size{};
};

struct online_session_item
{
    std::string session_id;
    std::int64_t user_id{};
    std::string username;
    std::string ip;
    std::string user_agent;
    std::string location;
    std::string isp;
    std::string login_at;
    std::string last_seen;
};

struct login_history_item
{
    std::int64_t id{};
    std::int64_t user_id{};
    std::string username;
    std::string ip;
    std::string location_text;
    std::string isp;
    std::string user_agent;
    std::string lookup_status;
    std::string login_at;
};

struct revocation_count
{
    std::int64_t revoked{};
};

struct runtime_setting_item
{
    std::string key;
    std::string value;
};

struct runtime_settings
{
    std::vector<runtime_setting_item> items;
};

[[nodiscard]] auto to_permissions(const std::vector<sys_menu>& menus) -> std::vector<admin_permission>;
[[nodiscard]] auto to_permission_tree(const std::vector<sys_menu>& menus)
    -> std::vector<admin_permission_tree>;
[[nodiscard]] auto to_audit_page(
    const framework::pagination::page_result<framework::audit_log_record>& result) -> audit_page_response;

} // namespace cnetboot::system

CNETMOD_JSON(
    cnetboot::system::admin_permission,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(parent_id),
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(type),
    CNETMOD_JSON_FIELD(code),
    CNETMOD_JSON_FIELD(route_path),
    CNETMOD_JSON_FIELD(component),
    CNETMOD_JSON_FIELD(icon),
    CNETMOD_JSON_FIELD(sort),
    CNETMOD_JSON_FIELD(visible),
    CNETMOD_JSON_FIELD(status))

CNETMOD_JSON(
    cnetboot::system::admin_permission_tree,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(parent_id),
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(type),
    CNETMOD_JSON_FIELD(code),
    CNETMOD_JSON_FIELD(route_path),
    CNETMOD_JSON_FIELD(component),
    CNETMOD_JSON_FIELD(icon),
    CNETMOD_JSON_FIELD(sort),
    CNETMOD_JSON_FIELD(visible),
    CNETMOD_JSON_FIELD(status),
    CNETMOD_JSON_FIELD(children))

CNETMOD_JSON(
    cnetboot::system::audit_record_item,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(actor_user_id),
    CNETMOD_JSON_FIELD(actor_username),
    CNETMOD_JSON_FIELD(action_name),
    CNETMOD_JSON_FIELD(resource_name),
    CNETMOD_JSON_FIELD(status_code),
    CNETMOD_JSON_FIELD(client_ip),
    CNETMOD_JSON_FIELD(user_agent),
    CNETMOD_JSON_FIELD(request_id),
    CNETMOD_JSON_FIELD(method),
    CNETMOD_JSON_FIELD(path),
    CNETMOD_JSON_FIELD(detail),
    CNETMOD_JSON_FIELD(created_at))

CNETMOD_JSON(
    cnetboot::system::audit_page_response,
    CNETMOD_JSON_FIELD(items),
    CNETMOD_JSON_FIELD(total),
    CNETMOD_JSON_FIELD(page),
    CNETMOD_JSON_FIELD(page_size))

CNETMOD_JSON(
    cnetboot::system::online_session_item,
    CNETMOD_JSON_FIELD(session_id),
    CNETMOD_JSON_FIELD(user_id),
    CNETMOD_JSON_FIELD(username),
    CNETMOD_JSON_FIELD(ip),
    CNETMOD_JSON_FIELD(user_agent),
    CNETMOD_JSON_FIELD(location),
    CNETMOD_JSON_FIELD(isp),
    CNETMOD_JSON_FIELD(login_at),
    CNETMOD_JSON_FIELD(last_seen))

CNETMOD_JSON(
    cnetboot::system::login_history_item,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(user_id),
    CNETMOD_JSON_FIELD(username),
    CNETMOD_JSON_FIELD(ip),
    CNETMOD_JSON_FIELD(location_text),
    CNETMOD_JSON_FIELD(isp),
    CNETMOD_JSON_FIELD(user_agent),
    CNETMOD_JSON_FIELD(lookup_status),
    CNETMOD_JSON_FIELD(login_at))

CNETMOD_JSON(cnetboot::system::revocation_count, CNETMOD_JSON_FIELD(revoked))

CNETMOD_JSON(cnetboot::system::runtime_setting_item, CNETMOD_JSON_FIELD(key), CNETMOD_JSON_FIELD(value))
