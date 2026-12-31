export module cnetboot.system.mapper.mysql_department_access_mapper;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.system.mapper.department_access_mapper;
import cnetboot.system.domain.sys_role_dept;
import cnetboot.system.domain.sys_dept;
import cnetboot.system.mapper.system_mapper_registry;

export namespace cnetboot::system {

class mysql_department_access_mapper final : public department_access_mapper
{
public:
    mysql_department_access_mapper(
        cnetmod::application::managed_repository<sys_role_dept> links,
        cnetmod::application::managed_repository<sys_dept> departments,
        std::shared_ptr<system_mapper_registry> registry);
    [[nodiscard]] auto assigned_departments(const std::vector<std::int64_t>& role_ids)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> override;
    [[nodiscard]] auto visible_departments(
        const std::vector<std::int64_t>& roots,
        department_selection selection)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> override;

private:
    cnetmod::application::managed_repository<sys_role_dept> links_;
    cnetmod::application::managed_repository<sys_dept> departments_;
    std::shared_ptr<system_mapper_registry> registry_;
};

} // namespace cnetboot::system
