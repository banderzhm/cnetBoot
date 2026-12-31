export module cnetboot.system.mapper.menu_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_menu;

export namespace cnetboot::system {

class menu_mapper
{
public:
    virtual ~menu_mapper() = default;
    [[nodiscard]] virtual auto find_by_role_ids(
        std::span<const std::int64_t> role_ids)
        -> cnetmod::task<std::expected<std::vector<sys_menu>, std::string>> = 0;
};

} // namespace cnetboot::system
