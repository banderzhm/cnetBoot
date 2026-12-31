export module cnetboot.tenant.mapper.webhook_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

export namespace cnetboot::tenant {

class webhook_mapper
{
public:
    virtual ~webhook_mapper() = default;
    [[nodiscard]] virtual auto remove_webhook(std::string id)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
    [[nodiscard]] virtual auto patch_webhook(
        const saas_webhook_record& row,
        bool endpoint,
        bool events,
        bool enabled) -> cnetmod::task<std::expected<std::optional<saas_webhook_record>, std::string>> = 0;
    [[nodiscard]] virtual auto save_webhook(const saas_webhook_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

} // namespace cnetboot::tenant
