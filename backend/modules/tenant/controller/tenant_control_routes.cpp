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
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.time;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.response;
import cnetboot.tenant.controller.file_routes;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.dto;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.commands;
import cnetboot.tenant.service.webhook_resource_store;

namespace cnetboot::tenant {
namespace detail {

namespace web = cnetboot::framework::web;

/// Declarative CRUD policy for tenant webhooks:
/// - Compile-time field firewall blocks encrypted_secret and tenant_id from reads/writes.
struct webhook_resource_spec
{
    using entity = saas_webhook_record;
    static constexpr std::string_view base_path = "/api/v1/saas/webhooks";
    static constexpr std::string_view tag = "saas";
    static constexpr std::string_view resource_name = "webhook";
    static constexpr std::string_view perm_prefix = "saas:webhook";
    static constexpr auto id_field = &entity::subscription_id;
    static constexpr auto tenant_field = &entity::tenant_id;
    static constexpr auto readable = web::fields<
        &entity::subscription_id,
        &entity::endpoint_url,
        &entity::events_json,
        &entity::enabled,
        &entity::created_at>;
    static constexpr auto writable = web::fields<
        &entity::endpoint_url,
        &entity::events_json,
        &entity::enabled>;
    static constexpr auto filterable = web::fields<&entity::enabled>;
};

} // namespace detail

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

} // namespace

void declare_tenant_control_routes(cnetmod::http::router& routes,
    tenant_control_context context)
{
    web::api_router api{routes, context.openapi, context.capsules};

    const bool contract = context.mode == web::route_mode::contract;
    const tenant_commands commands{context.mapper};
    if (contract || (context.capsules && context.api_keys))
    {
        api.post<dto::create_api_key_request>({
                .path = "/api/v1/saas/api-keys",
                .summary = "Issue a tenant-scoped API key",
                .operation_id = "createTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:create",
                .success_status = 201,
            },
            [keys = context.api_keys, commands](const saas::tenant_scope& scope,
                const dto::create_api_key_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_api_key_response>>
            {
                auto issued = co_await commands.issue(*keys, api_key_store::prepare_issue(scope, *body.name,
                    body.scopes.value_or(std::vector<std::string>{"*"}), body.ttlMs.value_or(0)));
                if (!issued) co_return std::unexpected{issued.error()};
                co_return dto::create_api_key_response{
                    .keyId = issued->record.key_id,
                    .prefix = issued->record.prefix,
                    .plaintext = issued->plaintext,
                    .expiresAtMs = issued->record.expires_at_ms,
                };
            })
            .del({
                .path = "/api/v1/saas/api-keys/:id",
                .summary = "Revoke a tenant-scoped API key",
                .operation_id = "revokeTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:delete",
            },
            [keys = context.api_keys, commands](const saas::tenant_scope& scope,
                const cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::revoke_api_key_response>>
            {
                const auto id = web::route_parameter(req, "id");
                auto result = co_await commands.revoke(*keys, scope, id);
                if (!result) co_return std::unexpected{result.error()};
                co_return dto::revoke_api_key_response{.revoked = true};
            });
    }

    if (contract || (context.capsules && context.webhooks))
    {
        std::shared_ptr<webhook_resource_service> service;
        if (!contract)
        {
            auto store = context.webhook_store ? context.webhook_store : std::make_shared<webhook_resource_store>();
            service = std::make_shared<webhook_resource_service>(std::move(store), context.webhooks);
        }
        auto hooks = contract ? web::service_api<webhook_resource_service>::offline(routes, context.openapi)
                              : web::service_api{api, service};
        hooks.crud<detail::webhook_resource_spec>([](auto& resource) {
            resource.without(web::crud_op::create)
                .page_bounds({.max_size = 50, .max_page = 200, .max_offset = 10'000})
                .strict_pagination(true);
        });

        // Typed create route sealing signingSecret via secret_vault (AES-256-GCM + tenant AAD).
        api.post<dto::create_webhook_request>({
                .path = "/api/v1/saas/webhooks",
                .summary = "Register a signed tenant webhook subscription",
                .operation_id = "createTenantWebhook",
                .tag = "saas",
                .permission = "saas:webhook:create",
                .success_status = 201,
            },
            [service, vault = context.vault](
                const saas::tenant_scope& scope,
                const dto::create_webhook_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_webhook_response>>
            {
                std::string sealed_secret = *body.signingSecret;
                if (vault)
                {
                    const auto sealed = vault->seal(scope, *body.signingSecret);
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
                const auto events = cnetmod::json::write(std::vector<std::string>{sub.events.begin(), sub.events.end()});
                if (!events) co_return std::unexpected{cnetboot::framework::error::error_code::system_internal_error};
                const auto saved = co_await service->create(saas_webhook_record{
                    .subscription_id = sub_id,
                    .tenant_id = std::string{scope.tenant_id()},
                    .endpoint_url = *body.endpointUrl,
                    .encrypted_secret = std::move(sealed_secret),
                    .events_json = *events,
                    .enabled = 1,
                    .created_at = cnetboot::framework::now_ms(),
                }, std::move(sub));
                if (!saved) co_return std::unexpected{saved.error()};

                co_return dto::create_webhook_response{
                    .subscriptionId = sub_id,
                    .enabled = true,
                };
            });
    }

    if (contract || (context.capsules && context.workspaces))
    {
        api.post<dto::create_invite_request>({
                .path = "/api/v1/saas/workspaces/invites",
                .summary = "Create a workspace invitation token",
                .operation_id = "createWorkspaceInvite",
                .tag = "saas",
                .permission = "saas:workspace:invite",
                .success_status = 201,
            },
            [workspaces = context.workspaces, commands](const saas::tenant_scope& scope,
                const dto::create_invite_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_invite_response>>
            {
                auto invite = co_await commands.invite(*workspaces,
                    saas::workspace_directory::prepare_create_invite(scope, *body.email,
                        body.role.value_or("member"), body.deptId.value_or(0), body.ttlMs.value_or(86'400'000)));
                if (!invite) co_return std::unexpected{invite.error()};
                co_return dto::create_invite_response{
                    .token = invite->token,
                    .tenantId = invite->tenant_id,
                    .role = invite->role,
                    .expiresAtMs = invite->expires_at_ms,
                };
            });
    }

    if (contract || (context.capsules && context.jobs))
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
                const auto found = jobs->find(scope, web::route_parameter(req, "id"));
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

    if (contract || (context.capsules && context.lifecycle))
    {
        api.post<dto::tenant_action_request>({
                .path = "/api/v1/saas/tenants/suspend",
                .summary = "Suspend the active tenant across all lifecycle participants",
                .operation_id = "suspendTenant",
                .tag = "saas",
                .permission = "saas:tenant:suspend",
            },
            [lifecycle = context.lifecycle](const saas::tenant_scope& scope,
                const dto::tenant_action_request&)
                -> cnetmod::task<web::typed_api_result<dto::tenant_suspend_response>>
            {
                const auto res = co_await lifecycle->suspend(scope);
                if (!res)
                    co_return std::unexpected{res.error()};
                co_return dto::tenant_suspend_response{
                    .tenantId = std::string{scope.tenant_id()},
                    .suspended = true,
                };
            });

        if (contract || context.storage)
        {
            api.post<dto::tenant_action_request>({
                    .path = "/api/v1/saas/tenants/export",
                    .summary = "Stream GDPR/compliance tenant data export into object storage",
                    .operation_id = "exportTenantArchive",
                    .tag = "saas",
                    .permission = "saas:tenant:export",
                },
                [lifecycle = context.lifecycle, storage = context.storage](
                    const saas::tenant_scope& scope,
                    const dto::tenant_action_request&)
                    -> cnetmod::task<web::typed_api_result<dto::tenant_export_response>>
                {
                    const auto key = std::format("exports/tenant-{}-{}.ndjson",
                        scope.tenant_id(), cnetboot::framework::now_ms());
                    const auto summary =
                        co_await lifecycle->export_to_storage(scope, *storage, key);
                    if (!summary)
                        co_return std::unexpected{summary.error()};
                    co_return dto::tenant_export_response{
                        .tenantId = std::string{scope.tenant_id()},
                        .recordCount = static_cast<std::uint64_t>(summary->record_count),
                        .objectKey = summary->artifact.key,
                        .sizeBytes = summary->artifact.size_bytes,
                    };
                });
        }
    }

    if (contract || (context.capsules && context.storage))
    {
        declare_file_routes(routes, {
            .capsules = context.capsules,
            .storage = context.storage,
            .openapi = context.openapi,
            .mode = context.mode,
        });
    }
}

} // namespace cnetboot::tenant
