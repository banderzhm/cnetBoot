export module cnetboot.tenant.dto.api_key_dto;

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

} // namespace cnetboot::tenant::dto
