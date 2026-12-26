/**
 * @brief Request and response DTOs for tenant control-plane and OIDC/SSO HTTP APIs.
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

struct create_api_key_response
{
    std::string keyId;
    std::string prefix;
    std::string plaintext;
    std::int64_t expiresAtMs{};
};

struct revoke_api_key_response
{
    bool revoked{true};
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

struct create_webhook_response
{
    std::string subscriptionId;
    bool enabled{true};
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

struct create_invite_response
{
    std::string token;
    std::string tenantId;
    std::string role;
    std::int64_t expiresAtMs{};
};

struct async_job_response
{
    std::string jobId;
    std::string kind;
    std::string status;
    int progressPercent{};
    std::string resultObjectKey;
    std::string errorMessage;
};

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

struct tenant_action_request
{
    std::optional<std::string> reason;
};

struct tenant_suspend_response
{
    std::string tenantId;
    bool suspended{true};
};

struct tenant_export_response
{
    std::string tenantId;
    std::uint64_t recordCount{};
    std::string objectKey;
    std::uint64_t sizeBytes{};
};

struct file_upload_response
{
    std::string tenantId;
    std::string key;
    std::string contentType;
    std::uint64_t sizeBytes{};
};

struct file_delete_response
{
    std::string key;
    bool deleted{true};
};

struct multipart_init_request
{
    std::optional<std::string> key;
    std::optional<std::string> contentType;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("key", key.value_or(""))
            .length("key", key.value_or(""), 1, 512);
    }
};

struct multipart_init_response
{
    std::string uploadId;
    std::string tenantId;
    std::string key;
    std::string contentType;
};

struct multipart_part_response
{
    std::string uploadId;
    std::uint32_t partNumber{};
    std::uint64_t sizeBytes{};
    std::string etag;
};

struct multipart_abort_response
{
    std::string uploadId;
    bool aborted{true};
};

} // namespace cnetboot::tenant::dto
