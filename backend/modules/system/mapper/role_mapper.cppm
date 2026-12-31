export module cnetboot.system.mapper.role_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_role;

export namespace cnetboot::system {

class role_mapper
{
public:
    virtual ~role_mapper() = default;
    [[nodiscard]] virtual auto find_by_user_id(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::vector<sys_role>, std::string>> = 0;
};

} // namespace cnetboot::system
