export module cnetboot.system.mapper.mysql_role_mapper;

import std;
import cnetboot.system.mapper.role_mapper;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_role;
import cnetboot.system.mapper.system_mapper_registry;

export namespace cnetboot::system {

/**
 * @brief Strongly typed role queries backed by the system XML registry.
 */
class mysql_role_mapper final : public role_mapper
{
public:
    mysql_role_mapper(
        cnetmod::application::managed_repository<sys_role> roles,
        std::shared_ptr<system_mapper_registry> registry);

    [[nodiscard]] auto find_by_user_id(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::vector<sys_role>, std::string>> override;

private:
    cnetmod::application::managed_repository<sys_role> roles_;
    std::shared_ptr<system_mapper_registry> registry_;
};

} // namespace cnetboot::system
