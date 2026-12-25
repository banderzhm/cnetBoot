
export module cnetboot.framework.web.saas_control_routes;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.api_key_webhook;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.web.openapi;

export namespace cnetboot::framework::web {


struct saas_control_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<cnetboot::framework::saas::api_key_store> api_keys;
    std::shared_ptr<cnetboot::framework::saas::webhook_dispatcher> webhooks;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces;
    std::shared_ptr<cnetboot::framework::saas::async_job_runner> jobs;
    std::shared_ptr<openapi_builder> openapi;
};


void declare_saas_control_routes(cnetmod::http::router& routes,
    saas_control_context context);

} // namespace cnetboot::framework::web
