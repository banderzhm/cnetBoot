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
            .length("username", username, 1, 128)
            .required("password", password);
    }
};

struct email_registration_request
{
    std::string email;
    std::string password;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("email", email)
            .length("email", email, 3, 128)
            .required("password", password)
            .length("password", password, 12, 128);
    }
};

struct email_registration_response
{
    std::string email;
    bool email_verified{false};
};

struct refresh_request
{
    std::string refresh_token;
};

struct token_response
{
    std::string access_token;
    std::string token_type{"Bearer"};
    std::string refresh_token;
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

CNETMOD_JSON(cnetboot::system::email_registration_request,
    CNETMOD_JSON_FIELD(email),
    CNETMOD_JSON_FIELD(password))

CNETMOD_JSON(cnetboot::system::email_registration_response,
    CNETMOD_JSON_FIELD(email),
    ::cnetmod::json::field("emailVerified", &_cnetmod_json_type::email_verified))

CNETMOD_JSON(cnetboot::system::refresh_request,
    ::cnetmod::json::field("refreshToken", &_cnetmod_json_type::refresh_token))

CNETMOD_JSON(cnetboot::system::token_response,
    ::cnetmod::json::field("accessToken", &_cnetmod_json_type::access_token),
    ::cnetmod::json::field("tokenType", &_cnetmod_json_type::token_type),
    ::cnetmod::json::field("refreshToken", &_cnetmod_json_type::refresh_token),
    ::cnetmod::json::field("expiresIn", &_cnetmod_json_type::expires_in))

CNETMOD_JSON(cnetboot::system::logout_response,
    CNETMOD_JSON_FIELD(revoked))
