module cnetboot.tenant.service.webhook_resource_service;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.dto.webhook_dto;
import cnetboot.tenant.service.webhook_service;

namespace cnetboot::tenant {

auto webhook_resource_service::subscribe(
    const framework::saas::tenant_scope& scope,
    const dto::create_webhook_request& body)
    -> cnetmod::task<std::expected<dto::create_webhook_response, error_code>>
{
    if (!body.endpointUrl || !body.signingSecret)
        co_return std::unexpected{error_code::request_invalid_argument};
    std::string sealed_secret = *body.signingSecret;
    if (vault_)
    {
        const auto sealed = vault_->seal(scope, *body.signingSecret);
        if (!sealed)
            co_return std::unexpected{sealed.error()};
        sealed_secret = *sealed;
    }

    const auto sub_id = std::format("whsub-{}", scope.tenant_id());
    webhook_subscription sub{
        .subscription_id = sub_id,
        .endpoint_url = *body.endpointUrl,
        .signing_secret = *body.signingSecret,
    };
    if (body.events && !body.events->empty())
    {
        for (const auto& ev : *body.events)
            sub.events.insert(ev);
    }
    else
    {
        sub.events.insert("*");
    }
    const auto events = cnetmod::json::write(
        std::vector<std::string>{sub.events.begin(), sub.events.end()});
    if (!events)
        co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
    const auto saved = co_await create(
        saas_webhook_record{
            .subscription_id = sub_id,
            .tenant_id = std::string{scope.tenant_id()},
            .endpoint_url = *body.endpointUrl,
            .encrypted_secret = std::move(sealed_secret),
            .events_json = *events,
            .enabled = 1,
            .created_at = cnetboot::framework::now_ms(),
        },
        std::move(sub));
    if (!saved)
        co_return std::unexpected{saved.error()};

    co_return dto::create_webhook_response{
        .subscriptionId = sub_id,
        .enabled = true,
    };
}

} // namespace cnetboot::tenant
