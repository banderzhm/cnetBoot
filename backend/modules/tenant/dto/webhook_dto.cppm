export module cnetboot.tenant.dto.webhook_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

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

} // namespace cnetboot::tenant::dto
