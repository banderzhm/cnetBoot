module cnetboot.system.dto.user;

import cnetmod.json;
import cnetboot.framework.pagination;

namespace cnetboot::system {

auto to_document(const user_dto& value) -> cnetmod::json::document
{
    return cnetmod::json::to_document(value).value_or(cnetmod::json::document{});
}

auto to_document(
    const cnetboot::framework::pagination::page_result<user_dto>& value)
    -> cnetmod::json::document
{
    return cnetmod::json::to_document(to_user_page_response(value))
        .value_or(cnetmod::json::document{});
}

} // namespace cnetboot::system
