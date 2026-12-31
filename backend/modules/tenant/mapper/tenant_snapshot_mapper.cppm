export module cnetboot.tenant.mapper.tenant_snapshot_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

export namespace cnetboot::tenant {

class tenant_snapshot_mapper
{
public:
    virtual ~tenant_snapshot_mapper() = default;
    [[nodiscard]] virtual auto list_api_keys()
        -> cnetmod::task<std::expected<std::vector<saas_api_key_record>, std::string>> = 0;
    [[nodiscard]] virtual auto list_webhooks()
        -> cnetmod::task<std::expected<std::vector<saas_webhook_record>, std::string>> = 0;
    [[nodiscard]] virtual auto list_invites()
        -> cnetmod::task<std::expected<std::vector<saas_workspace_invite_record>, std::string>> = 0;
};

} // namespace cnetboot::tenant
