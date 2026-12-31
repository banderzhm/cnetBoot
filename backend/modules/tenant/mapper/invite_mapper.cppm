export module cnetboot.tenant.mapper.invite_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

export namespace cnetboot::tenant {

class invite_mapper
{
public:
    virtual ~invite_mapper() = default;
    [[nodiscard]] virtual auto save_invite(const saas_workspace_invite_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

} // namespace cnetboot::tenant
