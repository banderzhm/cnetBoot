export module cnetboot.tenant.controller.tenant_control_controller;

import std;
import cnetboot.tenant.service.workspace_service;
import cnetmod.protocol.http;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.service.tenant_lifecycle_service;
import cnetboot.tenant.service.file_service;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_resource_service;

export namespace cnetboot::tenant {

struct tenant_control_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<api_key_service> api_keys;
    std::shared_ptr<webhook_resource_service> webhooks;
    std::shared_ptr<tenant_lifecycle_service> lifecycle;
    std::shared_ptr<file_service> files;
    std::shared_ptr<workspace_service> workspaces;
    std::shared_ptr<cnetboot::framework::saas::async_job_runner> jobs;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    cnetboot::framework::web::route_mode mode{cnetboot::framework::web::route_mode::live};
};

void declare_tenant_control_routes(cnetmod::http::router& routes,
    tenant_control_context context);

} // namespace cnetboot::tenant
