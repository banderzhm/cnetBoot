module;

#include <cnetmod/json.hpp>

export module cnetboot.system.dto.auth_dto;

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

} // namespace cnetboot::system

CNETMOD_JSON(
    cnetboot::system::email_registration_request,
    CNETMOD_JSON_FIELD(email),
    CNETMOD_JSON_FIELD(password))

CNETMOD_JSON(
    cnetboot::system::email_registration_response,
    CNETMOD_JSON_FIELD(email),
    ::cnetmod::json::field("emailVerified", &_cnetmod_json_type::email_verified))

CNETMOD_JSON(
    cnetboot::system::refresh_request,
    ::cnetmod::json::field("refreshToken", &_cnetmod_json_type::refresh_token))

CNETMOD_JSON(
    cnetboot::system::token_response,
    ::cnetmod::json::field("accessToken", &_cnetmod_json_type::access_token),
    ::cnetmod::json::field("tokenType", &_cnetmod_json_type::token_type),
    ::cnetmod::json::field("refreshToken", &_cnetmod_json_type::refresh_token),
    ::cnetmod::json::field("expiresIn", &_cnetmod_json_type::expires_in))

CNETMOD_JSON(cnetboot::system::logout_response, CNETMOD_JSON_FIELD(revoked))

export namespace cnetboot::system {

/**
 * @brief Role representation exposed to authenticated clients.
 */
struct role_dto
{
    std::int64_t id{};
    std::string name;
    std::string key;
};

/**
 * @brief Menu node returned as a hierarchical route tree.
 */
struct menu_dto
{
    std::int64_t id{};
    std::int64_t parent_id{};
    std::string name;
    std::string path;
    std::string component;
    std::string permission;
    std::string type;
    std::string icon;
    std::int32_t order{};
    std::vector<menu_dto> children;
};

/**
 * @brief Complete authorization snapshot for one user.
 */
struct authorization_dto
{
    std::int64_t user_id{};
    std::vector<role_dto> roles;
    std::vector<std::string> permissions;
    std::vector<menu_dto> menus;
};

} // namespace cnetboot::system

CNETMOD_JSON(
    cnetboot::system::role_dto,
    CNETMOD_JSON_FIELD(id),
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(key))

CNETMOD_JSON(
    cnetboot::system::menu_dto,
    CNETMOD_JSON_FIELD(id),
    ::cnetmod::json::field("parentId", &_cnetmod_json_type::parent_id),
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(path),
    CNETMOD_JSON_FIELD(component),
    CNETMOD_JSON_FIELD(permission),
    CNETMOD_JSON_FIELD(type),
    CNETMOD_JSON_FIELD(icon),
    CNETMOD_JSON_FIELD(order),
    CNETMOD_JSON_FIELD(children))

CNETMOD_JSON(
    cnetboot::system::authorization_dto,
    ::cnetmod::json::field("userId", &_cnetmod_json_type::user_id),
    CNETMOD_JSON_FIELD(roles),
    CNETMOD_JSON_FIELD(permissions),
    CNETMOD_JSON_FIELD(menus))
