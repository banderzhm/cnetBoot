export module cnetboot.tenant.dto.workspace_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct create_invite_request
{
    std::optional<std::string> email;
    std::optional<std::string> role;
    std::optional<std::uint64_t> deptId;
    std::optional<std::int64_t> ttlMs;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.email("email", email.value_or(""))
            .one_of(
                "role",
                role.value_or("member"),
                {"owner", "admin", "manager", "editor", "member", "viewer"});
    }
};

struct create_invite_response
{
    std::string token;
    std::string tenantId;
    std::string role;
    std::int64_t expiresAtMs{};
};

} // namespace cnetboot::tenant::dto
