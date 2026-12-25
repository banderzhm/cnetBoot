module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.tenant_control_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.validation;
import cnetboot.tenant.service.api_key_webhook;

namespace cnetboot::tenant {
namespace detail {

struct create_api_key_body
{
    std::optional<std::string> name;
    std::optional<std::vector<std::string>> scopes;
    std::optional<std::int64_t> ttlMs;
};

struct create_webhook_body
{
    std::optional<std::string> endpointUrl;
    std::optional<std::string> signingSecret;
    std::optional<std::vector<std::string>> events;
};

struct create_invite_body
{
    std::optional<std::string> email;
    std::optional<std::string> role;
    std::optional<std::uint64_t> deptId;
    std::optional<std::int64_t> ttlMs;
};

} // namespace detail

namespace {

using detail::create_api_key_body;
using detail::create_invite_body;
using detail::create_webhook_body;
using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

[[nodiscard]] auto job_status_name(saas::job_status status) noexcept -> std::string_view
{
    switch (status)
    {
    case saas::job_status::pending:   return "pending";
    case saas::job_status::running:   return "running";
    case saas::job_status::completed: return "completed";
    case saas::job_status::failed:    return "failed";
    case saas::job_status::cancelled: return "cancelled";
    }
    return "pending";
}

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
        api.post<create_api_key_body>({
                .path = "/api/v1/saas/api-keys",
                .summary = "Issue a tenant-scoped API key",
                .operation_id = "createTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:create",
                .success_status = 201,
            },
            [keys = context.api_keys](const saas::tenant_scope& scope,
                const create_api_key_body& body) -> cnetmod::task<web::api_result>
            {
                web::validator v;
                v.required("name", body.name.value_or(""))
                    .length("name", body.name.value_or(""), 1, 128);
                if (!v.finish())
                    co_return std::unexpected{error_code::request_invalid_argument};

                const auto issued = keys->issue(scope, *body.name,
                    body.scopes.value_or(std::vector<std::string>{"*"}),
                    body.ttlMs.value_or(0));
                co_return cnetmod::json::object({
                    {"keyId", issued.record.key_id},
                    {"prefix", issued.record.prefix},
                    {"plaintext", issued.plaintext},
                    {"expiresAtMs", issued.record.expires_at_ms},
                });
            })
            .del({
                .path = "/api/v1/saas/api-keys/:id",
                .summary = "Revoke a tenant-scoped API key",
                .operation_id = "revokeTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:delete",
            },
            [keys = context.api_keys](const saas::tenant_scope& scope,
                const cnetmod::http::request_context& req) -> cnetmod::task<web::api_result>
            {
                const auto id = req.param("id");
                if (id.empty() || !keys->revoke(scope, id))
                    co_return std::unexpected{error_code::request_not_found};
                co_return cnetmod::json::object({{"revoked", true}});
            });
    }

    if (context.capsules && context.webhooks)
    {
        api.post<create_webhook_body>({
                .path = "/api/v1/saas/webhooks",
                .summary = "Register a signed tenant webhook subscription",
                .operation_id = "createTenantWebhook",
                .tag = "saas",
                .permission = "saas:webhook:create",
                .success_status = 201,
            },
            [webhooks = context.webhooks](const saas::tenant_scope& scope,
                const create_webhook_body& body) -> cnetmod::task<web::api_result>
            {
                web::validator v;
                v.required("endpointUrl", body.endpointUrl.value_or(""))
                    .required("signingSecret", body.signingSecret.value_or(""));
                if (!v.finish())
                    co_return std::unexpected{error_code::request_invalid_argument};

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
                co_return cnetmod::json::object({
                    {"subscriptionId", sub_id},
                    {"enabled", true},
                });
            });
    }

    if (context.capsules && context.workspaces)
    {
        api.post<create_invite_body>({
                .path = "/api/v1/saas/workspaces/invites",
                .summary = "Create a workspace invitation token",
                .operation_id = "createWorkspaceInvite",
                .tag = "saas",
                .permission = "saas:workspace:invite",
                .success_status = 201,
            },
            [workspaces = context.workspaces](const saas::tenant_scope& scope,
                const create_invite_body& body) -> cnetmod::task<web::api_result>
            {
                web::validator v;
                v.email("email", body.email.value_or(""))
                    .one_of("role", body.role.value_or("member"),
                        {"owner", "admin", "manager", "editor", "member", "viewer"});
                if (!v.finish())
                    co_return std::unexpected{error_code::request_invalid_argument};

                const auto invite = workspaces->create_invite(scope, *body.email,
                    body.role.value_or("member"), body.deptId.value_or(0),
                    body.ttlMs.value_or(86'400'000));
                co_return cnetmod::json::object({
                    {"token", invite.token},
                    {"tenantId", invite.tenant_id},
                    {"role", invite.role},
                    {"expiresAtMs", invite.expires_at_ms},
                });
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
                const cnetmod::http::request_context& req) -> cnetmod::task<web::api_result>
            {
                const auto found = jobs->find(scope, req.param("id"));
                if (!found)
                    co_return std::unexpected{found.error()};
                co_return cnetmod::json::object({
                    {"jobId", found->job_id},
                    {"kind", found->kind},
                    {"status", std::string{job_status_name(found->status)}},
                    {"progressPercent", found->progress_percent},
                    {"resultObjectKey", found->result_object_key},
                    {"errorMessage", found->error_message},
                });
            });
    }
}

} // namespace cnetboot::tenant
