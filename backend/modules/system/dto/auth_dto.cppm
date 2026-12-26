module;

#include <cnetmod/json.hpp>

export module cnetboot.system.dto.auth;

import std;
import cnetmod.json;
import cnetboot.framework.web.validation;

export namespace cnetboot::system {

struct login_request
{
    std::string username;
    std::string password;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("username", username)
            .length("username", username, 1, 64)
            .required("password", password);
    }
};

struct token_response
{
    std::string access_token;
    std::string token_type{"Bearer"};
    std::int64_t expires_in{};
};

struct logout_response
{
    bool revoked{true};
};

[[nodiscard]] auto to_document(const token_response& value)
    -> cnetmod::json::document;
[[nodiscard]] auto revoked_document() -> cnetmod::json::document;

} // namespace cnetboot::system

CNETMOD_JSON(cnetboot::system::token_response,
    ::cnetmod::json::field("accessToken", &_cnetmod_json_type::access_token),
    ::cnetmod::json::field("tokenType", &_cnetmod_json_type::token_type),
    ::cnetmod::json::field("expiresIn", &_cnetmod_json_type::expires_in))

CNETMOD_JSON(cnetboot::system::logout_response,
    CNETMOD_JSON_FIELD(revoked))
