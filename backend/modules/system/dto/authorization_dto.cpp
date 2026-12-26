module cnetboot.system.dto.authorization;

import cnetmod.json;

namespace cnetboot::system {

auto to_document(const role_dto& value) -> cnetmod::json::document
{
    return cnetmod::json::to_document(value).value_or(cnetmod::json::document{});
}

auto to_document(const menu_dto& value) -> cnetmod::json::document
{
    return cnetmod::json::to_document(value).value_or(cnetmod::json::document{});
}

auto to_document(const authorization_dto& value) -> cnetmod::json::document
{
    return cnetmod::json::to_document(value).value_or(cnetmod::json::document{});
}

} // namespace cnetboot::system
