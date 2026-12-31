module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.system.dto.role_dto;

import std;
import cnetboot.system.domain.sys_role;
import cnetboot.framework.pagination;
import cnetmod.json;

export namespace cnetboot::system {

struct admin_role_item
{
    std::int64_t id{};
    std::string name;
    std::string code;
    int sort{};
    std::string status;
};

struct admin_role_page
{
    std::vector<admin_role_item> items;
    std::int64_t total{};
    int page{};
    int page_size{};
};

[[nodiscard]] inline auto to_role_page_response(framework::pagination::page_result<sys_role> rows)
    -> admin_role_page
{
    admin_role_page out{.total = rows.total, .page = rows.page, .page_size = rows.page_size};
    out.items.reserve(rows.items.size());
    for (auto& role : rows.items)
        out.items.push_back(
            {.id = role.role_id,
                .name = std::move(role.role_name),
                .code = std::move(role.role_key),
                .sort = role.role_sort,
                .status = role.status == 0 ? "active" : "disabled"});
    return out;
}

} // namespace cnetboot::system

CNETMOD_JSON(
    cnetboot::system::admin_role_item,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(code),
    CNETMOD_JSON_FIELD(sort),
    CNETMOD_JSON_FIELD(status))

CNETMOD_JSON(
    cnetboot::system::admin_role_page,
    CNETMOD_JSON_FIELD(items),
    CNETMOD_JSON_FIELD(total),
    CNETMOD_JSON_FIELD(page),
    CNETMOD_JSON_FIELD(page_size))
