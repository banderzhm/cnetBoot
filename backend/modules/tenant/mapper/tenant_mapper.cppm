/**
 * @brief ORM-backed persistence mapper for V008 tenant control-plane entities.
 */
export module cnetboot.tenant.mapper;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.tenant.domain.records;

export namespace cnetboot::tenant {

class tenant_mapper
{
public:
    tenant_mapper(
        cnetmod::application::managed_repository<saas_api_key_record> api_keys,
        cnetmod::application::managed_repository<saas_webhook_record> webhooks,
        cnetmod::application::managed_repository<saas_workspace_invite_record> invites) noexcept;

    [[nodiscard]] auto save_api_key(const saas_api_key_record& row)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto remove_webhook(std::string id)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto patch_webhook(const saas_webhook_record& row,
        bool endpoint, bool events, bool enabled)
        -> cnetmod::task<std::expected<std::optional<saas_webhook_record>, std::string>>;

    [[nodiscard]] auto save_webhook(const saas_webhook_record& row)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto save_invite(const saas_workspace_invite_record& row)
        -> cnetmod::task<std::expected<void, std::string>>;

    [[nodiscard]] auto list_api_keys()
        -> cnetmod::task<std::expected<std::vector<saas_api_key_record>, std::string>>;

    [[nodiscard]] auto list_webhooks()
        -> cnetmod::task<std::expected<std::vector<saas_webhook_record>, std::string>>;

    [[nodiscard]] auto list_invites()
        -> cnetmod::task<std::expected<std::vector<saas_workspace_invite_record>, std::string>>;

private:
    cnetmod::application::managed_repository<saas_api_key_record> api_keys_;
    cnetmod::application::managed_repository<saas_webhook_record> webhooks_;
    cnetmod::application::managed_repository<saas_workspace_invite_record> invites_;
};

} // namespace cnetboot::tenant
