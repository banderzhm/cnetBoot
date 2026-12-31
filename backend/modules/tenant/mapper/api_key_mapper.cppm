export module cnetboot.tenant.mapper.api_key_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.tenant.domain.tenant_record;

export namespace cnetboot::tenant {

class api_key_mapper
{
public:
    virtual ~api_key_mapper() = default;
    [[nodiscard]] virtual auto save_api_key(const saas_api_key_record& row)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

} // namespace cnetboot::tenant
