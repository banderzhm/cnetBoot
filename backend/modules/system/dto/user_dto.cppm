module;

#include <cnetmod/json.hpp>

export module cnetboot.system.dto.user;

import std;
import cnetmod.json;
import cnetboot.framework.pagination;

export namespace cnetboot::system {

/**
 * @brief Public system-user representation returned by administration APIs.
 */
struct user_dto
{
    std::int64_t id{};
    std::int64_t department_id{};
    std::string department_name;
    std::string username;
    std::string nickname;
    std::string email;
    bool enabled{};
};

struct user_page_response
{
    std::vector<user_dto> rows;
    std::int64_t total{};
    int page{};
    int pageSize{};
};

[[nodiscard]] inline auto to_user_page_response(
    cnetboot::framework::pagination::page_result<user_dto> value)
    -> user_page_response
{
    return user_page_response{
        .rows = std::move(value.items),
        .total = value.total,
        .page = value.page,
        .pageSize = value.page_size,
    };
}

[[nodiscard]] auto to_document(const user_dto& value)
    -> cnetmod::json::document;
[[nodiscard]] auto to_document(
    const cnetboot::framework::pagination::page_result<user_dto>& value)
    -> cnetmod::json::document;

} // namespace cnetboot::system

CNETMOD_JSON(cnetboot::system::user_dto,
    CNETMOD_JSON_FIELD(id),
    ::cnetmod::json::field("departmentId", &_cnetmod_json_type::department_id),
    ::cnetmod::json::field("departmentName", &_cnetmod_json_type::department_name),
    CNETMOD_JSON_FIELD(username),
    CNETMOD_JSON_FIELD(nickname),
    CNETMOD_JSON_FIELD(email),
    CNETMOD_JSON_FIELD(enabled))

CNETMOD_JSON(cnetboot::system::user_page_response,
    CNETMOD_JSON_FIELD(rows),
    CNETMOD_JSON_FIELD(total),
    CNETMOD_JSON_FIELD(page),
    CNETMOD_JSON_FIELD(pageSize))
