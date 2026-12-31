/**
 * @brief Cold-start MySQL hydration service for tenant control-plane stores
 *        (API keys, encrypted webhook subscriptions, and workspace invites).
 */
export module cnetboot.tenant.service.tenant_hydrator;

import std;
import cnetmod.coro.task;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.security.secret_vault;
import cnetboot.tenant.mapper.tenant_snapshot_mapper;
import cnetboot.tenant.service.api_key_service;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.webhook_resource_store;

export namespace cnetboot::tenant {

struct tenant_hydration_targets
{
    std::shared_ptr<tenant_snapshot_mapper> source;
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<api_key_store> api_keys;
    std::shared_ptr<webhook_dispatcher> webhooks;
    std::shared_ptr<webhook_resource_store> webhook_store;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces;
    std::shared_ptr<cnetboot::security::secret_vault> vault;
};

struct tenant_hydration_report
{
    std::size_t api_keys{0};
    std::size_t webhooks{0};
    std::size_t invites{0};
    std::vector<std::string> warnings;
};

[[nodiscard]] auto hydrate_tenant_control_plane(tenant_hydration_targets targets)
    -> cnetmod::task<tenant_hydration_report>;

} // namespace cnetboot::tenant
