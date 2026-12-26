/**
 * @brief Request DTOs for tenant control-plane and OIDC/SSO HTTP APIs.
 *        Declared in a named module namespace for compile-time OpenAPI 3.1
 *        reflection and automatic RFC 9457 validation via api_router.
 */
export module cnetboot.tenant.dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct create_api_key_request
{
    std::optional<std::string> name;
    std::optional<std::vector<std::string>> scopes;
    std::optional<std::int64_t> ttlMs;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("name", name.value_or(""))
            .length("name", name.value_or(""), 1, 128);
    }
};

struct create_webhook_request
{
    std::optional<std::string> endpointUrl;
    std::optional<std::string> signingSecret;
    std::optional<std::vector<std::string>> events;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("endpointUrl", endpointUrl.value_or(""))
            .required("signingSecret", signingSecret.value_or(""));
    }
};

struct create_invite_request
{
    std::optional<std::string> email;
    std::optional<std::string> role;
    std::optional<std::uint64_t> deptId;
    std::optional<std::int64_t> ttlMs;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.email("email", email.value_or(""))
            .one_of("role", role.value_or("member"),
                {"owner", "admin", "manager", "editor", "member", "viewer"});
    }
};

struct oidc_callback_request
{
    std::optional<std::string> code;
    std::optional<std::string> state;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("code", code.value_or(""))
            .required("state", state.value_or(""));
    }
};

} // namespace cnetboot::tenant::dto
