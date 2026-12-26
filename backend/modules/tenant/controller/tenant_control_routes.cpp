module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.tenant_control_routes;

import std;
import cnetmod.core.buffer;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetmod.protocol.http.semantics;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.time;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.query;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.response;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.dto;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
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

constexpr std::size_t max_file_upload_bytes{10U * 1024U * 1024U};
constexpr std::uint64_t stream_download_chunk_bytes{64U * 1024U};

struct byte_range
{
    std::uint64_t start{0};
    std::uint64_t end{0};
};

/// Parses a single RFC 9110 byte range ("bytes=start-end", "bytes=start-", "bytes=-suffix").
[[nodiscard]] auto parse_single_byte_range(std::string_view header, std::uint64_t total)
    -> std::optional<byte_range>
{
    if (total == 0U || !header.starts_with("bytes="))
        return std::nullopt;
    const auto spec = header.substr(6);
    if (spec.empty() || spec.contains(','))
        return std::nullopt;
    const auto dash = spec.find('-');
    if (dash == std::string_view::npos)
        return std::nullopt;

    const auto left = spec.substr(0, dash);
    const auto right = spec.substr(dash + 1);
    if (left.empty() && right.empty())
        return std::nullopt;

    if (left.empty())
    {
        std::uint64_t suffix = 0;
        const auto [p, ec] = std::from_chars(right.data(), right.data() + right.size(), suffix);
        if (ec != std::errc{} || p != right.data() + right.size() || suffix == 0U)
            return std::nullopt;
        const auto len = std::min(suffix, total);
        return byte_range{.start = total - len, .end = total - 1U};
    }

    std::uint64_t start = 0;
    {
        const auto [p, ec] = std::from_chars(left.data(), left.data() + left.size(), start);
        if (ec != std::errc{} || p != left.data() + left.size() || start >= total)
            return std::nullopt;
    }

    if (right.empty())
        return byte_range{.start = start, .end = total - 1U};

    std::uint64_t end = 0;
    {
        const auto [p, ec] = std::from_chars(right.data(), right.data() + right.size(), end);
        if (ec != std::errc{} || p != right.data() + right.size() || end < start)
            return std::nullopt;
    }
    return byte_range{.start = start, .end = std::min(end, total - 1U)};
}

[[nodiscard]] auto parse_part_number_param(std::string_view raw)
    -> std::optional<std::uint32_t>
{
    if (raw.empty())
        return std::nullopt;
    std::uint32_t value = 0;
    const auto [p, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (ec != std::errc{} || p != raw.data() + raw.size() || value == 0U)
        return std::nullopt;
    return value;
}

[[nodiscard]] auto sanitize_download_filename(std::string_view key) -> std::string
{
    const auto slash = key.find_last_of("/\\");
    const std::string_view base =
        slash == std::string_view::npos ? key : key.substr(slash + 1);
    std::string out;
    out.reserve(base.size());
    for (const char ch : base)
    {
        const unsigned char u = static_cast<unsigned char>(ch);
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
            (u >= '0' && u <= '9') || ch == '.' || ch == '_' || ch == '-')
        {
            out.push_back(ch);
        }
    }
    if (out.empty() || out == "." || out == "..")
        return "download.bin";
    return out;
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
        api.post<dto::create_api_key_request>({
                .path = "/api/v1/saas/api-keys",
                .summary = "Issue a tenant-scoped API key",
                .operation_id = "createTenantApiKey",
                .tag = "saas",
                .permission = "saas:apikey:create",
                .success_status = 201,
            },
            [keys = context.api_keys, mapper = context.mapper](const saas::tenant_scope& scope,
                const dto::create_api_key_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_api_key_response>>
            {
                const auto issued = keys->issue(scope, *body.name,
                    body.scopes.value_or(std::vector<std::string>{"*"}),
                    body.ttlMs.value_or(0));
                if (mapper)
                {
                    std::vector<std::string> scope_vec(
                        issued.record.scopes.begin(), issued.record.scopes.end());
                    (void)co_await mapper->save_api_key(saas_api_key_record{
                        .key_id = issued.record.key_id,
                        .tenant_id = issued.record.tenant_id,
                        .name = issued.record.name,
                        .prefix = issued.record.prefix,
                        .key_hash = issued.record.key_hash,
                        .scopes_json = cnetmod::json::to_document(scope_vec)
                            .and_then([](const auto& d) {
                                return cnetmod::json::write_document(d);
                            })
                            .value_or("[\"*\"]"),
                        .expires_at_ms = issued.record.expires_at_ms,
                        .revoked = issued.record.revoked ? 1 : 0,
                        .created_at_ms = issued.record.created_at_ms,
                    });
                }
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
            [keys = context.api_keys, mapper = context.mapper](const saas::tenant_scope& scope,
                const cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::revoke_api_key_response>>
            {
                const auto id = req.param("id");
                if (id.empty() || !keys->revoke(scope, id))
                    co_return std::unexpected{error_code::request_not_found};
                if (mapper)
                {
                    if (const auto rec = keys->find_by_id(id))
                    {
                        std::vector<std::string> scope_vec(
                            rec->scopes.begin(), rec->scopes.end());
                        (void)co_await mapper->save_api_key(saas_api_key_record{
                            .key_id = rec->key_id,
                            .tenant_id = rec->tenant_id,
                            .name = rec->name,
                            .prefix = rec->prefix,
                            .key_hash = rec->key_hash,
                            .scopes_json = cnetmod::json::to_document(scope_vec)
                                .and_then([](const auto& d) {
                                    return cnetmod::json::write_document(d);
                                })
                                .value_or("[\"*\"]"),
                            .expires_at_ms = rec->expires_at_ms,
                            .revoked = 1,
                            .created_at_ms = rec->created_at_ms,
                        });
                    }
                }
                co_return dto::revoke_api_key_response{.revoked = true};
            });
    }

    if (context.capsules && context.webhooks)
    {
        auto store = context.webhook_store
            ? context.webhook_store
            : std::make_shared<webhook_resource_store>();

        // Declarative multi-tenant CRUD (list / read / update / delete) with
        // compile-time field firewall hiding encrypted_secret and per-endpoint pagination bounds.
        web::resource<detail::webhook_resource_spec>(api, store)
            .without(web::crud_op::create)
            .page_bounds({.max_size = 50, .max_page = 200, .max_offset = 10'000})
            .strict_pagination(true)
            .mount();

        // Typed create route sealing signingSecret via secret_vault (AES-256-GCM + tenant AAD).
        api.post<dto::create_webhook_request>({
                .path = "/api/v1/saas/webhooks",
                .summary = "Register a signed tenant webhook subscription",
                .operation_id = "createTenantWebhook",
                .tag = "saas",
                .permission = "saas:webhook:create",
                .success_status = 201,
            },
            [webhooks = context.webhooks, store, vault = context.vault](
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
                webhooks->register_subscription(scope, std::move(sub));

                (void)co_await store->save(saas_webhook_record{
                    .subscription_id = sub_id,
                    .tenant_id = std::string{scope.tenant_id()},
                    .endpoint_url = *body.endpointUrl,
                    .encrypted_secret = std::move(sealed_secret),
                    .enabled = 1,
                    .created_at = cnetboot::framework::now_ms(),
                }, true);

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
            [workspaces = context.workspaces, mapper = context.mapper](const saas::tenant_scope& scope,
                const dto::create_invite_request& body)
                -> cnetmod::task<web::typed_api_result<dto::create_invite_response>>
            {
                const auto invite = workspaces->create_invite(scope, *body.email,
                    body.role.value_or("member"), body.deptId.value_or(0),
                    body.ttlMs.value_or(86'400'000));
                if (mapper)
                {
                    (void)co_await mapper->save_invite(saas_workspace_invite_record{
                        .token = invite.token,
                        .tenant_id = invite.tenant_id,
                        .email = invite.email,
                        .role = invite.role,
                        .dept_id = invite.dept_id,
                        .expires_at_ms = invite.expires_at_ms,
                        .accepted = invite.accepted ? 1 : 0,
                        .created_at = cnetboot::framework::now_ms(),
                    });
                }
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

    if (context.capsules && context.lifecycle)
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

        if (context.storage)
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

    if (context.capsules && context.storage)
    {
        api.raw_put({
                .path = "/api/v1/files",
                .summary = "Upload a tenant-scoped file to local or S3 object storage (?key=<path>)",
                .operation_id = "uploadTenantFile",
                .tag = "files",
                .permission = "saas:file:write",
                .success_status = 201,
            },
            [capsules = context.capsules, storage = context.storage](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = web::api_router::extract_scope(req, capsules.get());
                if (!scope)
                {
                    web::respond_error(req, scope.error());
                    co_return;
                }
                const auto key = web::query::value(req.query_string(), "key");
                if (!key || key->empty())
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto payload = co_await req.read_full_body();
                if (payload.size() > max_file_upload_bytes)
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto raw_ct = req.get_header("Content-Type");
                std::string content_type = raw_ct.empty()
                    ? std::string{"application/octet-stream"}
                    : std::string{raw_ct};
                std::span<const std::byte> bytes{};
                std::vector<std::byte> form_owned;
                if (cnetmod::http::parse_content_type(content_type).mime == "multipart/form-data")
                {
                    const auto form = req.parse_form();
                    if (!form || (*form)->file_count() == 0U)
                    {
                        web::respond_error(req, error_code::request_invalid_argument);
                        co_return;
                    }
                    const auto& uploaded_file = (*form)->all_files().front();
                    if (uploaded_file.size() > max_file_upload_bytes)
                    {
                        web::respond_error(req, error_code::request_invalid_argument);
                        co_return;
                    }
                    form_owned = uploaded_file.data;
                    if (!uploaded_file.content_type.empty())
                        content_type = uploaded_file.content_type;
                    bytes = std::span<const std::byte>{form_owned};
                }
                else
                {
                    bytes = std::span<const std::byte>{
                        reinterpret_cast<const std::byte*>(payload.data()),
                        payload.size(),
                    };
                }
                const auto stored = co_await storage->put(
                    *scope, *key, bytes, std::move(content_type));
                if (!stored)
                {
                    web::respond_error(req, stored.error());
                    co_return;
                }
                web::api_router::respond_expected<dto::file_upload_response>(
                    req,
                    dto::file_upload_response{
                        .tenantId = stored->tenant_id,
                        .key = stored->key,
                        .contentType = stored->content_type,
                        .sizeBytes = stored->size_bytes,
                    },
                    cnetmod::http::status::created);
            });

        api.raw_get({
                .path = "/api/v1/files",
                .summary = "Stream or Range-download a tenant-scoped file (?key=<path>, supports HTTP Range)",
                .operation_id = "downloadTenantFile",
                .tag = "files",
                .permission = "saas:file:read",
            },
            [capsules = context.capsules, storage = context.storage](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = web::api_router::extract_scope(req, capsules.get());
                if (!scope)
                {
                    web::respond_error(req, scope.error());
                    co_return;
                }
                const auto key = web::query::value(req.query_string(), "key");
                if (!key || key->empty())
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto info = co_await storage->stat(*scope, *key);
                if (!info)
                {
                    web::respond_error(req, info.error());
                    co_return;
                }

                const std::uint64_t total = info->size_bytes;
                const auto range_hdr = req.get_header("Range");
                std::uint64_t start = 0U;
                std::uint64_t end = total == 0U ? 0U : total - 1U;
                bool partial = false;
                if (!range_hdr.empty())
                {
                    const auto parsed = parse_single_byte_range(range_hdr, total);
                    if (!parsed)
                    {
                        req.resp()
                            .set_status(cnetmod::http::status::range_not_satisfiable)
                            .set_header("Accept-Ranges", "bytes")
                            .set_header("Content-Range", std::format("bytes */{}", total));
                        co_return;
                    }
                    start = parsed->start;
                    end = parsed->end;
                    partial = true;
                }

                const std::uint64_t content_length =
                    total == 0U ? 0U : (end - start + 1U);
                const auto filename = sanitize_download_filename(*key);
                auto& resp = req.resp();
                resp.set_status(partial
                        ? cnetmod::http::status::partial_content
                        : cnetmod::http::status::ok)
                    .set_header("Content-Type", "application/octet-stream")
                    .set_header("Accept-Ranges", "bytes")
                    .set_header("Content-Length", std::to_string(content_length))
                    .set_header("X-Content-Type-Options", "nosniff")
                    .set_header("Content-Disposition",
                        std::format("attachment; filename=\"{}\"", filename));
                if (partial)
                {
                    resp.set_header("Content-Range",
                        std::format("bytes {}-{}/{}", start, end, total));
                }
                if (content_length == 0U)
                    co_return;

                struct stream_cursor
                {
                    std::shared_ptr<cnetboot::framework::storage::object_storage> store;
                    saas::tenant_scope scope;
                    std::string key;
                    std::uint64_t offset{0};
                    std::uint64_t remaining{0};
                };
                auto cursor = std::make_shared<stream_cursor>(stream_cursor{
                    .store = storage,
                    .scope = *scope,
                    .key = *key,
                    .offset = start,
                    .remaining = content_length,
                });
                auto body_source = std::make_shared<cnetmod::http::response_body_source>(
                    [cursor](cnetmod::cancel_token& token)
                        -> cnetmod::task<std::optional<cnetmod::http::request_body_chunk>>
                    {
                        if (token.is_cancelled() || cursor->remaining == 0U)
                            co_return std::nullopt;
                        const auto want =
                            std::min(cursor->remaining, stream_download_chunk_bytes);
                        const auto chunk = co_await cursor->store->get_range(
                            cursor->scope, cursor->key, cursor->offset, want);
                        if (!chunk || chunk->empty())
                        {
                            cursor->remaining = 0U;
                            co_return std::nullopt;
                        }
                        cursor->offset += chunk->size();
                        cursor->remaining -= chunk->size();
                        cnetmod::http::request_body_chunk out(chunk->size());
                        std::memcpy(out.data(), chunk->data(), chunk->size());
                        co_return out;
                    },
                    content_length);
                resp.set_body_source(std::move(body_source));
            });

        api.del({
                .path = "/api/v1/files",
                .summary = "Delete a tenant-scoped file from local or S3 object storage (?key=<path>)",
                .operation_id = "deleteTenantFile",
                .tag = "files",
                .permission = "saas:file:delete",
            },
            [storage = context.storage](const saas::tenant_scope& scope,
                cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::file_delete_response>>
            {
                const auto key = web::query::value(req.query_string(), "key");
                if (!key || key->empty())
                    co_return std::unexpected{error_code::request_invalid_argument};
                const auto removed = co_await storage->remove(scope, *key);
                if (!removed)
                    co_return std::unexpected{removed.error()};
                co_return dto::file_delete_response{
                    .key = *key,
                    .deleted = true,
                };
            });

        api.raw_head({
                .path = "/api/v1/files",
                .summary = "Inspect tenant-scoped file metadata and Accept-Ranges capability (?key=<path>)",
                .operation_id = "headTenantFile",
                .tag = "files",
                .permission = "saas:file:read",
            },
            [capsules = context.capsules, storage = context.storage](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = web::api_router::extract_scope(req, capsules.get());
                if (!scope)
                {
                    web::respond_error(req, scope.error());
                    co_return;
                }
                const auto key = web::query::value(req.query_string(), "key");
                if (!key || key->empty())
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto info = co_await storage->stat(*scope, *key);
                if (!info)
                {
                    web::respond_error(req, info.error());
                    co_return;
                }
                const auto filename = sanitize_download_filename(*key);
                req.resp()
                    .set_status(cnetmod::http::status::ok)
                    .set_header("Content-Type", "application/octet-stream")
                    .set_header("Accept-Ranges", "bytes")
                    .set_header("Content-Length", std::to_string(info->size_bytes))
                    .set_header("X-Content-Type-Options", "nosniff")
                    .set_header("Content-Disposition",
                        std::format("attachment; filename=\"{}\"", filename));
            });

        api.post<dto::multipart_init_request>({
                .path = "/api/v1/files/multipart/init",
                .summary = "Initiate a resumable multipart file upload",
                .operation_id = "initMultipartFileUpload",
                .tag = "files",
                .permission = "saas:file:write",
                .success_status = 201,
            },
            [storage = context.storage](const saas::tenant_scope& scope,
                const dto::multipart_init_request& body)
                -> cnetmod::task<web::typed_api_result<dto::multipart_init_response>>
            {
                const auto init = co_await storage->init_multipart(
                    scope,
                    *body.key,
                    body.contentType.value_or("application/octet-stream"));
                if (!init)
                    co_return std::unexpected{init.error()};
                co_return dto::multipart_init_response{
                    .uploadId = init->upload_id,
                    .tenantId = init->tenant_id,
                    .key = init->key,
                    .contentType = init->content_type,
                };
            });

        api.raw_put({
                .path = "/api/v1/files/multipart/:uploadId/parts/:partNumber",
                .summary = "Upload or overwrite one numbered part of a multipart upload",
                .operation_id = "uploadMultipartFilePart",
                .tag = "files",
                .permission = "saas:file:write",
            },
            [capsules = context.capsules, storage = context.storage](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = web::api_router::extract_scope(req, capsules.get());
                if (!scope)
                {
                    web::respond_error(req, scope.error());
                    co_return;
                }
                const auto upload_id = req.param("uploadId");
                const auto part_num = parse_part_number_param(req.param("partNumber"));
                if (upload_id.empty() || !part_num)
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto payload = co_await req.read_full_body();
                if (payload.size() > max_file_upload_bytes)
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto bytes = std::span<const std::byte>{
                    reinterpret_cast<const std::byte*>(payload.data()),
                    payload.size(),
                };
                const auto part = co_await storage->upload_part(
                    *scope, upload_id, *part_num, bytes);
                if (!part)
                {
                    web::respond_error(req, part.error());
                    co_return;
                }
                web::api_router::respond_expected<dto::multipart_part_response>(
                    req,
                    dto::multipart_part_response{
                        .uploadId = std::string{upload_id},
                        .partNumber = part->part_number,
                        .sizeBytes = part->size_bytes,
                        .etag = part->etag,
                    },
                    cnetmod::http::status::ok);
            });

        api.raw_post({
                .path = "/api/v1/files/multipart/:uploadId/complete",
                .summary = "Stream-merge all uploaded parts into the final tenant file",
                .operation_id = "completeMultipartFileUpload",
                .tag = "files",
                .permission = "saas:file:write",
                .success_status = 201,
            },
            [capsules = context.capsules, storage = context.storage](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = web::api_router::extract_scope(req, capsules.get());
                if (!scope)
                {
                    web::respond_error(req, scope.error());
                    co_return;
                }
                const auto upload_id = req.param("uploadId");
                if (upload_id.empty())
                {
                    web::respond_error(req, error_code::request_invalid_argument);
                    co_return;
                }
                const auto stored = co_await storage->complete_multipart(*scope, upload_id);
                if (!stored)
                {
                    web::respond_error(req, stored.error());
                    co_return;
                }
                web::api_router::respond_expected<dto::file_upload_response>(
                    req,
                    dto::file_upload_response{
                        .tenantId = stored->tenant_id,
                        .key = stored->key,
                        .contentType = stored->content_type,
                        .sizeBytes = stored->size_bytes,
                    },
                    cnetmod::http::status::created);
            });

        api.del({
                .path = "/api/v1/files/multipart/:uploadId",
                .summary = "Abort a multipart upload and purge temporary part files",
                .operation_id = "abortMultipartFileUpload",
                .tag = "files",
                .permission = "saas:file:write",
            },
            [storage = context.storage](const saas::tenant_scope& scope,
                cnetmod::http::request_context& req)
                -> cnetmod::task<web::typed_api_result<dto::multipart_abort_response>>
            {
                const auto upload_id = req.param("uploadId");
                if (upload_id.empty())
                    co_return std::unexpected{error_code::request_invalid_argument};
                const auto res = co_await storage->abort_multipart(scope, upload_id);
                if (!res)
                    co_return std::unexpected{res.error()};
                co_return dto::multipart_abort_response{
                    .uploadId = std::string{upload_id},
                    .aborted = true,
                };
            });
    }
}

} // namespace cnetboot::tenant
