export module cnetboot.tenant.controller.tenant_control_routes;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::tenant {

struct tenant_control_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<api_key_store> api_keys;
    std::shared_ptr<webhook_dispatcher> webhooks;
    std::shared_ptr<webhook_resource_store> webhook_store;
    std::shared_ptr<cnetboot::security::secret_vault> vault;
    std::shared_ptr<cnetboot::framework::saas::tenant_lifecycle_coordinator> lifecycle;
    std::shared_ptr<cnetboot::framework::storage::object_storage> storage;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces;
    std::shared_ptr<cnetboot::framework::saas::async_job_runner> jobs;
    std::shared_ptr<tenant_mapper> mapper;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    cnetboot::framework::web::route_mode mode{cnetboot::framework::web::route_mode::live};
};

void declare_tenant_control_routes(cnetmod::http::router& routes,
    tenant_control_context context);

} // namespace cnetboot::tenant
