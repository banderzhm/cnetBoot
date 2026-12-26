module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.tenant_control_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.tenant.dto;
import cnetboot.tenant.service.api_key_webhook;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

} // namespace

void declare_tenant_control_routes(cnetmod::http::router& routes,
    tenant_control_context context)
{
    web::api_router api{routes, context.openapi, context.capsules};

    if (context.openapi)
    {
        api.raw_get({
                .path = "/openapi.json",
                .summary = "Export OpenAPI 3.1 specification",
                .operation_id = "getOpenApiSpec",
                .tag = "platform",
                .is_anonymous = true,
            },
            [spec = context.openapi](cnetmod::http::request_context& req)
                -> cnetmod::task<void>
            {
                web::respond_document(req, spec->build_document());
                co_return;
            });
    }

    if (context.capsules && context.api_keys)
    {
        api.post<dto::create_api_key_request>({
                .path = "/api/v1/saas/api-keys",
                .summary = "Issue a tenant-scoped API key",
                .operation_id = "createTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:create",
                .success_status = 201,
            },
            [keys = context.api_keys](const saas::tenant_scope& scope,
                const dto::create_api_key_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_api_key_response>>
            {
                const auto issued = keys->issue(scope, *body.name,
                    body.scopes.value_or(std::vector<std::string>{"*"}),
                    body.ttlMs.value_or(0));
                co_return dto::create_api_key_response{
                    .keyId = issued.record.key_id,
                    .prefix = issued.record.prefix,
                    .plaintext = issued.plaintext,
                    .expiresAtMs = issued.record.expires_at_ms,
                };
            })
            .del({
                .path = "/api/v1/saas/api-keys/:id",
                .summary = "Revoke a tenant-scoped API key",
                .operation_id = "revokeTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:delete",
            },
            [keys = context.api_keys](const saas::tenant_scope& scope,
                const cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::revoke_api_key_response>>
            {
                const auto id = req.param("id");
                if (id.empty() || !keys->revoke(scope, id))
                    co_return std::unexpected{error_code::request_not_found};
                co_return dto::revoke_api_key_response{.revoked = true};
            });
    }

    if (context.capsules && context.webhooks)
    {
        api.post<dto::create_webhook_request>({
                .path = "/api/v1/saas/webhooks",
                .summary = "Register a signed tenant webhook subscription",
                .operation_id = "createTenantWebhook",
                .tag = "saas",
                .permission = "saas:webhook:create",
                .success_status = 201,
            },
            [webhooks = context.webhooks](const saas::tenant_scope& scope,
                const dto::create_webhook_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_webhook_response>>
            {
                webhook_subscription sub{
                    .subscription_id = std::format("whsub-{}", scope.tenant_id()),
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
                const auto sub_id = sub.subscription_id;
                webhooks->register_subscription(scope, std::move(sub));
                co_return dto::create_webhook_response{
                    .subscriptionId = sub_id,
                    .enabled = true,
                };
            });
    }

    if (context.capsules && context.workspaces)
    {
        api.post<dto::create_invite_request>({
                .path = "/api/v1/saas/workspaces/invites",
                .summary = "Create a workspace invitation token",
                .operation_id = "createWorkspaceInvite",
                .tag = "saas",
                .permission = "saas:workspace:invite",
                .success_status = 201,
            },
            [workspaces = context.workspaces](const saas::tenant_scope& scope,
                const dto::create_invite_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_invite_response>>
            {
                const auto invite = workspaces->create_invite(scope, *body.email,
                    body.role.value_or("member"), body.deptId.value_or(0),
                    body.ttlMs.value_or(86'400'000));
                co_return dto::create_invite_response{
                    .token = invite.token,
                    .tenantId = invite.tenant_id,
                    .role = invite.role,
                    .expiresAtMs = invite.expires_at_ms,
                };
            });
    }

    if (context.capsules && context.jobs)
    {
        api.get({
                .path = "/api/v1/saas/jobs/:id",
                .summary = "Query tenant async job status and progress",
                .operation_id = "getTenantAsyncJob",
                .tag = "saas",
                .permission = "saas:job:read",
            },
            [jobs = context.jobs](const saas::tenant_scope& scope,
                const cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::async_job_response>>
            {
                const auto found = jobs->find(scope, req.param("id"));
                if (!found)
                    co_return std::unexpected{found.error()};
                co_return dto::async_job_response{
                    .jobId = found->job_id,
                    .kind = found->kind,
                    .status = std::string{saas::to_string(found->status)},
                    .progressPercent = found->progress_percent,
                    .resultObjectKey = found->result_object_key,
                    .errorMessage = found->error_message,
                };
            });
    }
}

} // namespace cnetboot::tenant
