module cnetboot.system.dto.auth;

import cnetmod.json;

namespace cnetboot::system {

auto to_document(const token_response& value) -> cnetmod::json::document
{
    return cnetmod::json::to_document(value).value_or(cnetmod::json::document{});
}

auto revoked_document() -> cnetmod::json::document
{
    return cnetmod::json::to_document(logout_response{.revoked = true})
        .value_or(cnetmod::json::document{});
}

} // namespace cnetboot::system
