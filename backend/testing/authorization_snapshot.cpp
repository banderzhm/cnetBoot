import std;
import cnetmod.json;
import cnetmod.orm;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.domain.sys_role;
import cnetboot.system.domain.sys_user;

import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.system.mapper.role_mapper;
import cnetboot.system.mapper.menu_mapper;
import cnetboot.system.mapper.department_access_mapper;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.domain.user_projection;
import cnetboot.system.mapper.user_mapper;
import cnetboot.system.service.permission_service;
import cnetboot.system.service.user_service;
import cnetboot.system.dto.user_dto;
import cnetboot.framework.pagination;

namespace {
namespace sys = cnetboot::system;

struct grants final : sys::role_mapper, sys::menu_mapper, sys::department_access_mapper
{
    bool available{true};
    auto find_by_user_id(std::int64_t)
        -> cnetmod::task<std::expected<std::vector<sys::sys_role>, std::string>> override
    {
        co_return std::vector<sys::sys_role>{
            {.role_id = 3, .data_scope = static_cast<int>(sys::role_data_scope::custom)},
            {.role_id = 4, .data_scope = static_cast<int>(sys::role_data_scope::department_tree)}
        };
    }
    auto find_by_role_ids(std::span<const std::int64_t> ids)
        -> cnetmod::task<std::expected<std::vector<sys::sys_menu>, std::string>> override
    {
        if (ids.size() != 2)
            co_return std::unexpected{"incorrect menu inputs"};
        co_return std::vector<sys::sys_menu>{};
    }
    using ids_result = cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>>;
    auto assigned_departments(const std::vector<std::int64_t>& ids) -> ids_result override
    {
        if (ids != std::vector<std::int64_t>{3})
            co_return std::unexpected{"incorrect role filter"};
        co_return std::vector<std::int64_t>{9};
    }
    auto visible_departments(const std::vector<std::int64_t>& roots, sys::department_selection mode)
        -> ids_result override
    {
        if (!available)
            co_return std::unexpected{"offline"};
        if (mode == sys::department_selection::exact && roots == std::vector<std::int64_t>{9})
            co_return roots;
        if (mode == sys::department_selection::subtree && roots == std::vector<std::int64_t>{7})
            co_return std::vector<std::int64_t>{9, 7};
        co_return std::unexpected{"incorrect department filter"};
    }
};

struct users final : sys::user_mapper
{
    std::optional<sys::sys_user> row;
    using write_result = cnetmod::task<std::expected<void, std::string>>;
    auto find(std::int64_t id)
        -> cnetmod::task<std::expected<std::optional<sys::sys_user>, std::string>> override
    {
        if (row && row->user_id == id)
            co_return row;
        co_return std::optional<sys::sys_user>{};
    }
    auto find_page(std::size_t, std::size_t, std::string_view)
        -> cnetmod::task<std::expected<sys::user_query_page, std::string>> override
    {
        co_return sys::user_query_page{.rows = {{.user_id = 42, .dept_name = "Support"}}, .total = 1};
    }
    auto create(sys::sys_user& value) -> write_result override
    {
        value.user_id = 42;
        row = value;
        co_return {};
    }
    auto update(sys::sys_user& value) -> write_result override
    {
        row = value;
        co_return {};
    }
    auto remove(std::int64_t) -> write_result override
    {
        row.reset();
        co_return {};
    }
};
} // namespace

auto main() -> int
{
    cnetboot::system::authorization_dto original{
        .user_id = 42,
        .roles = {{.id = 3, .name = "Editor", .key = "editor"}},
        .permissions = {"system:user:list"},
        .menus = {{.id = 1, .name = "System", .children = {{.id = 2, .parent_id = 1, .name = "Users"}}}},
    };
    const auto encoded = cnetmod::json::write(original);
    if (!encoded)
        return 1;
    const auto decoded = cnetmod::json::parse<cnetboot::system::authorization_dto>(*encoded);
    if (!decoded || decoded->user_id != 42 || decoded->roles.size() != 1 ||
        decoded->roles.front().key != "editor" || decoded->permissions != original.permissions ||
        decoded->menus.size() != 1 || decoded->menus.front().children.size() != 1 ||
        decoded->menus.front().children.front().name != "Users")
        return 2;

    const cnetboot::system::sys_role new_role{};
    if (new_role.data_scope != static_cast<int>(cnetboot::system::role_data_scope::self))
        return 3;

    cnetmod::orm::data_permission_interceptor<cnetboot::system::sys_user> filter{
        cnetmod::orm::data_permission_scope{
            .include_owner = true,
            .owner_id = 42,
            .partition_ids = {7, 9},
        }
    };
    auto guarded = filter.apply(
        cnetmod::orm::sql_operation::query,
        {.sql = "SELECT u.* FROM sys_user u WHERE u.deleted = 0"});
    if (!guarded || !guarded->sql.contains("u.dept_id IN") || !guarded->sql.contains("u.user_id =") ||
        guarded->parameters.size() != 3)
        return 4;
    auto source = std::make_shared<grants>();
    sys::permission_service permissions{source, source, source};
    auto principal = cnetmod::sync_wait(permissions.principal(42, 7));
    if (!principal || principal->data_permission.unrestricted ||
        principal->data_permission.partition_ids != std::vector<std::int64_t>{7, 9})
        return 5;
    source->available = false;
    if (cnetmod::sync_wait(permissions.principal(42, 7)))
        return 6;

    sys::user_service service{std::make_unique<users>()};
    sys::sys_user record{};
    record.user_name = "editor";
    record.nick_name = "Editor";
    record.password_hash = "fixture";
    auto created = cnetmod::sync_wait(service.create(record));
    if (!created || created->id != 42)
        return 7;
    record.user_id = 42;
    record.nick_name = "Updated";
    if (!cnetmod::sync_wait(service.update(record)))
        return 8;
    auto found = cnetmod::sync_wait(service.get(42));
    if (!found || !*found || (**found).nickname != "Updated")
        return 9;
    auto page = cnetmod::sync_wait(service.page({}, ""));
    if (!page || page->items.size() != 1 || page->items.front().department_name != "Support")
        return 10;
    if (!cnetmod::sync_wait(service.remove(42)))
        return 11;
    auto missing = cnetmod::sync_wait(service.get(42));
    if (!missing || *missing)
        return 12;
    return 0;
}
