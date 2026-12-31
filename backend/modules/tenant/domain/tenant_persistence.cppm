export module cnetboot.tenant.domain.tenant_persistence;

import std;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

export namespace cnetboot::tenant {

class api_key_writer
{
public:
    virtual ~api_key_writer() = default;
    [[nodiscard]] virtual auto save_api_key(const saas_api_key_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

class webhook_repository
{
public:
    virtual ~webhook_repository() = default;
    [[nodiscard]] virtual auto remove_webhook(std::string id)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
    [[nodiscard]] virtual auto patch_webhook(const saas_webhook_record& row,
        bool endpoint, bool events, bool enabled)
        -> cnetmod::task<std::expected<std::optional<saas_webhook_record>, std::string>> = 0;
    [[nodiscard]] virtual auto save_webhook(const saas_webhook_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

class invite_writer
{
public:
    virtual ~invite_writer() = default;
    [[nodiscard]] virtual auto save_invite(const saas_workspace_invite_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

class tenant_snapshot_reader
{
public:
    virtual ~tenant_snapshot_reader() = default;
    [[nodiscard]] virtual auto list_api_keys()
        -> cnetmod::task<std::expected<std::vector<saas_api_key_record>, std::string>> = 0;
    [[nodiscard]] virtual auto list_webhooks()
        -> cnetmod::task<std::expected<std::vector<saas_webhook_record>, std::string>> = 0;
    [[nodiscard]] virtual auto list_invites()
        -> cnetmod::task<std::expected<std::vector<saas_workspace_invite_record>, std::string>> = 0;
};

} // namespace cnetboot::tenant
