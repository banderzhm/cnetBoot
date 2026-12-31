export module cnetboot.system.mapper.mysql_menu_mapper;

import std;
import cnetboot.system.mapper.menu_mapper;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.mapper.system_mapper_registry;

export namespace cnetboot::system {

/**
 * @brief Strongly typed menu queries backed by the system XML registry.
 */
class mysql_menu_mapper final : public menu_mapper
{
public:
    mysql_menu_mapper(cnetmod::application::managed_repository<sys_menu> menus,
        std::shared_ptr<system_mapper_registry> registry);

    [[nodiscard]] auto find_by_role_ids(
        std::span<const std::int64_t> role_ids)
        -> cnetmod::task<std::expected<std::vector<sys_menu>, std::string>> override;

private:
    cnetmod::application::managed_repository<sys_menu> menus_;
    std::shared_ptr<system_mapper_registry> registry_;
};

} // namespace cnetboot::system
