export module cnetboot.tenant.dto.oidc_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct oidc_authorize_response
{
    std::string provider;
    std::string state;
    std::string authorizeUrl;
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

struct workspace_membership_item
{
    std::string tenantId;
    std::string role;
    std::uint64_t deptId{};
};

struct oidc_callback_response
{
    std::uint64_t userId{};
    std::string provider;
    std::string email;
    std::vector<workspace_membership_item> workspaces;
};

} // namespace cnetboot::tenant::dto
