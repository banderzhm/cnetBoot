
module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.tenant_control_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.authorization;
import cnetboot.framework.tenant;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.validation;
import cnetboot.tenant.service.api_key_webhook;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
using web::anonymous;
using web::respond_document;
using web::respond_error;
using web::validator;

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

[[nodiscard]] auto resolve_scope(const cnetmod::http::request_context& req,
    const saas::tenant_capsule_store& store)
    -> std::expected<saas::tenant_scope, error_code>
{
    const auto tenant_id = cnetboot::framework::tenant::current_tenant(req);
    if (auto issued = saas::tenant_scope_issuer::issue_from_store(store, tenant_id))
        return std::move(*issued);
    return std::unexpected{error_code::tenant_invalid};
}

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
    if (context.openapi)
    {
        context.openapi
            ->add_operation({
                .method = "GET",
                .path = "/openapi.json",
                .summary = "Export OpenAPI 3.1 specification",
                .operation_id = "getOpenApiSpec",
                .tags = {"platform"},
                .requires_auth = false,
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/saas/api-keys",
                .summary = "Issue a tenant-scoped API key",
                .operation_id = "createTenantApiKey",
                .tags = {"saas"},
                .permission = "saas:apikey:create",
                .success_status = 201,
            })
            .add_operation({
                .method = "DELETE",
                .path = "/api/v1/saas/api-keys/{id}",
                .summary = "Revoke a tenant-scoped API key",
                .operation_id = "revokeTenantApiKey",
                .tags = {"saas"},
                .permission = "saas:apikey:delete",
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/saas/webhooks",
                .summary = "Register a signed tenant webhook subscription",
                .operation_id = "createTenantWebhook",
                .tags = {"saas"},
                .permission = "saas:webhook:create",
                .success_status = 201,
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/saas/workspaces/invites",
                .summary = "Create a workspace invitation token",
                .operation_id = "createWorkspaceInvite",
                .tags = {"saas"},
                .permission = "saas:workspace:invite",
                .success_status = 201,
            })
            .add_operation({
                .method = "GET",
                .path = "/api/v1/saas/jobs/{id}",
                .summary = "Query tenant async job status and progress",
                .operation_id = "getTenantAsyncJob",
                .tags = {"saas"},
                .permission = "saas:job:read",
            });

        routes.get(
            "/openapi.json",
            [spec = context.openapi](cnetmod::http::request_context& req)
                -> cnetmod::task<void>
            {
                respond_document(req, spec->build_document());
                co_return;
            },
            anonymous());
    }

    if (context.capsules && context.api_keys)
    {
        routes.post(
            "/api/v1/saas/api-keys",
            [capsules = context.capsules, keys = context.api_keys](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = resolve_scope(req, *capsules);
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto body = cnetmod::json::parse_lenient<create_api_key_body>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                validator v;
                v.required("name", body->name.value_or(""))
                    .length("name", body->name.value_or(""), 1, 128);
                if (const auto ok = v.finish(); !ok)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }

                const auto issued = keys->issue(*scope, *body->name,
                    body->scopes.value_or(std::vector<std::string>{"*"}),
                    body->ttlMs.value_or(0));
                respond_document(req, cnetmod::json::object({
                    {"keyId", issued.record.key_id},
                    {"prefix", issued.record.prefix},
                    {"plaintext", issued.plaintext},
                    {"expiresAtMs", issued.record.expires_at_ms},
                }));
                co_return;
            },
            cnetboot::security::requires_permission("saas:apikey:create"));

        routes.del(
            "/api/v1/saas/api-keys/:id",
            [capsules = context.capsules, keys = context.api_keys](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = resolve_scope(req, *capsules);
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto id = req.param("id");
                if (id.empty() || !keys->revoke(*scope, id))
                {
                    respond_error(req, error_code::request_not_found);
                    co_return;
                }
                respond_document(req, cnetmod::json::object({{"revoked", true}}));
                co_return;
            },
            cnetboot::security::requires_permission("saas:apikey:delete"));
    }

    if (context.capsules && context.webhooks)
    {
        routes.post(
            "/api/v1/saas/webhooks",
            [capsules = context.capsules, webhooks = context.webhooks](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = resolve_scope(req, *capsules);
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto body = cnetmod::json::parse_lenient<create_webhook_body>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                validator v;
                v.required("endpointUrl", body->endpointUrl.value_or(""))
                    .required("signingSecret", body->signingSecret.value_or(""));
                if (const auto ok = v.finish(); !ok)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }

                webhook_subscription sub{
                    .subscription_id = std::format("whsub-{}", scope->tenant_id()),
                    .endpoint_url = *body->endpointUrl,
                    .signing_secret = *body->signingSecret,
                };
                if (body->events && !body->events->empty())
                {
                    for (const auto& ev : *body->events)
                        sub.events.insert(ev);
                }
                else
                {
                    sub.events.insert("*");
                }
                const auto sub_id = sub.subscription_id;
                webhooks->register_subscription(*scope, std::move(sub));
                respond_document(req, cnetmod::json::object({
                    {"subscriptionId", sub_id},
                    {"enabled", true},
                }));
                co_return;
            },
            cnetboot::security::requires_permission("saas:webhook:create"));
    }

    if (context.capsules && context.workspaces)
    {
        routes.post(
            "/api/v1/saas/workspaces/invites",
            [capsules = context.capsules, workspaces = context.workspaces](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = resolve_scope(req, *capsules);
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto body = cnetmod::json::parse_lenient<create_invite_body>(
                    co_await req.read_full_body());
                if (!body)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                validator v;
                v.email("email", body->email.value_or(""))
                    .one_of("role", body->role.value_or("member"),
                        {"owner", "admin", "manager", "editor", "member", "viewer"});
                if (const auto ok = v.finish(); !ok)
                {
                    respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }

                const auto invite = workspaces->create_invite(*scope, *body->email,
                    body->role.value_or("member"), body->deptId.value_or(0),
                    body->ttlMs.value_or(86'400'000));
                respond_document(req, cnetmod::json::object({
                    {"token", invite.token},
                    {"tenantId", invite.tenant_id},
                    {"role", invite.role},
                    {"expiresAtMs", invite.expires_at_ms},
                }));
                co_return;
            },
            cnetboot::security::requires_permission("saas:workspace:invite"));
    }

    if (context.capsules && context.jobs)
    {
        routes.get(
            "/api/v1/saas/jobs/:id",
            [capsules = context.capsules, jobs = context.jobs](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = resolve_scope(req, *capsules);
                if (!scope)
                {
                    respond_error(req, scope.error());
                    co_return;
                }
                const auto found = jobs->find(*scope, req.param("id"));
                if (!found)
                {
                    respond_error(req, found.error());
                    co_return;
                }
                respond_document(req, cnetmod::json::object({
                    {"jobId", found->job_id},
                    {"kind", found->kind},
                    {"status", std::string{job_status_name(found->status)}},
                    {"progressPercent", found->progress_percent},
                    {"resultObjectKey", found->result_object_key},
                    {"errorMessage", found->error_message},
                }));
                co_return;
            },
            cnetboot::security::requires_permission("saas:job:read"));
    }
}

} // namespace cnetboot::tenant
