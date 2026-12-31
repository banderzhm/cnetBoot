module cnetboot.tenant.service.tenant_hydrator;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.security.secret_vault;
import cnetboot.tenant.mapper.tenant_snapshot_mapper;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.webhook_resource_store;

namespace cnetboot::tenant {

auto hydrate_tenant_control_plane(tenant_hydration_targets targets)
    -> cnetmod::task<tenant_hydration_report>
{
    namespace saas = cnetboot::framework::saas;
    tenant_hydration_report report;
    if (!targets.source)
        co_return report;

    if (targets.api_keys)
    {
        if (const auto keys = co_await targets.source->list_api_keys())
        {
            for (const auto& row : *keys)
            {
                api_key_record rec{
                    .key_id = row.key_id,
                    .tenant_id = row.tenant_id,
                    .name = row.name,
                    .prefix = row.prefix,
                    .key_hash = row.key_hash,
                    .created_at_ms = row.created_at_ms,
                    .expires_at_ms = row.expires_at_ms,
                    .revoked = row.revoked != 0,
                };
                if (const auto parsed =
                        cnetmod::json::parse<std::vector<std::string>>(row.scopes_json))
                {
                    for (const auto& s : *parsed)
                        rec.scopes.insert(s);
                }
                if (rec.scopes.empty())
                    rec.scopes.insert("*");
                co_await targets.api_keys->hydrate(std::move(rec));
            }
            report.api_keys = keys->size();
        }
        else
        {
            report.warnings.push_back(
                std::format("API key hydration skipped: {}", keys.error()));
        }
    }

    if (targets.webhook_store || targets.webhooks)
    {
        if (const auto hooks = co_await targets.source->list_webhooks())
        {
            for (const auto& row : *hooks)
            {
                if (targets.webhook_store)
                    co_await targets.webhook_store->hydrate(row);
                if (targets.webhooks)
                {
                    std::string secret = row.encrypted_secret;
                    if (targets.vault && targets.capsules)
                    {
                        if (const auto scope = saas::tenant_scope_issuer::issue_from_store(
                                *targets.capsules, row.tenant_id))
                        {
                            if (const auto unsealed =
                                    targets.vault->unseal(*scope, row.encrypted_secret))
                            {
                                secret = *unsealed;
                            }
                        }
                    }
                    webhook_subscription sub{
                        .subscription_id = row.subscription_id,
                        .tenant_id = row.tenant_id,
                        .endpoint_url = row.endpoint_url,
                        .signing_secret = std::move(secret),
                        .enabled = row.enabled != 0,
                    };
                    if (const auto parsed =
                            cnetmod::json::parse<std::vector<std::string>>(row.events_json))
                    {
                        for (const auto& ev : *parsed)
                            sub.events.insert(ev);
                    }
                    if (sub.events.empty())
                        sub.events.insert("*");
                    co_await targets.webhooks->hydrate(std::move(sub));
                }
            }
            report.webhooks = hooks->size();
        }
        else
        {
            report.warnings.push_back(
                std::format("webhook hydration skipped: {}", hooks.error()));
        }
    }

    if (targets.workspaces)
    {
        if (const auto invites = co_await targets.source->list_invites())
        {
            for (const auto& row : *invites)
            {
                co_await targets.workspaces->hydrate_invite(saas::workspace_invite{
                    .token = row.token,
                    .tenant_id = row.tenant_id,
                    .email = row.email,
                    .role = row.role,
                    .dept_id = row.dept_id,
                    .expires_at_ms = row.expires_at_ms,
                    .accepted = row.accepted != 0,
                });
            }
            report.invites = invites->size();
        }
        else
        {
            report.warnings.push_back(
                std::format("workspace invite hydration skipped: {}", invites.error()));
        }
    }

    co_return report;
}

} // namespace cnetboot::tenant
