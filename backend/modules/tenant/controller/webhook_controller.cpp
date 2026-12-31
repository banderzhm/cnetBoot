module cnetboot.tenant.controller.webhook_controller;

import std;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.service.webhook_resource_service;
import cnetboot.tenant.dto.webhook_dto;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.domain.tenant_record;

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

namespace web = cnetboot::framework::web;

void bind_webhook(cnetboot::framework::web::service_api<webhook_resource_service> api)
{
    api.crud<detail::webhook_resource_spec>([](auto& resource) {
        resource.without(web::crud_op::create)
            .page_bounds({.max_size = 50, .max_page = 200, .max_offset = 10'000})
            .strict_pagination(true);
    });

    // Typed create route sealing signingSecret via secret_vault (AES-256-GCM + tenant AAD).
    api.post<&webhook_resource_service::subscribe>({
            .path = "/api/v1/saas/webhooks",
            .summary = "Register a signed tenant webhook subscription",
            .operation_id = "createTenantWebhook",
            .tag = "saas",
            .permission = "saas:webhook:create",
            .success_status = 201,
        });
}

} // namespace cnetboot::tenant
