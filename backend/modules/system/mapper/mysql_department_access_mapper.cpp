module cnetboot.system.mapper.mysql_department_access_mapper;

import std;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.system.mapper.mapper_error;

namespace cnetboot::system {

mysql_department_access_mapper::mysql_department_access_mapper(
    cnetmod::application::managed_repository<sys_role_dept> links,
    cnetmod::application::managed_repository<sys_dept> departments,
    std::shared_ptr<system_mapper_registry> registry)
    : links_{std::move(links)},
      departments_{std::move(departments)},
      registry_{std::move(registry)}
{
    if (!registry_)
        throw std::invalid_argument{"department access requires a mapper registry"};
}

auto mysql_department_access_mapper::assigned_departments(const std::vector<std::int64_t>& role_ids)
    -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>>
{
    if (role_ids.empty())
        co_return std::vector<std::int64_t>{};
    cnetmod::orm::query_wrapper<sys_role_dept> query;
    query.in(&sys_role_dept::role_id, role_ids);
    auto links = co_await links_.list(query);
    if (!links.ok())
        co_return std::unexpected{failure_of(links)};
    std::vector<std::int64_t> result;
    for (const auto& link : links.data)
        if (link.dept_id > 0)
            result.push_back(link.dept_id);
    co_return result;
}

auto mysql_department_access_mapper::visible_departments(
    const std::vector<std::int64_t>& roots,
    department_selection selection) -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>>
{
    if (roots.empty())
        co_return std::vector<std::int64_t>{};
    const auto registry = registry_->snapshot();
    if (!registry)
        co_return std::unexpected(std::string{"system XML mapper registry is not ready"});

    cnetmod::orm::param_context parameters;
    if (selection == department_selection::subtree)
    {
        if (roots.size() != 1)
            co_return std::unexpected(std::string{"department tree requires one root"});
        parameters.set("departmentId", roots.front());
    }
    else
    {
        std::vector<cnetmod::orm::param_context> departments;
        departments.reserve(roots.size());
        for (const auto id : roots)
        {
            cnetmod::orm::param_context department;
            department.set("value", id);
            departments.push_back(std::move(department));
        }
        parameters.add_collection("departmentIds", std::move(departments));
    }
    auto result = co_await departments_.select_xml(
        *registry,
        selection == department_selection::subtree ? "SystemDepartmentMapper.findSubtree"
                                                   : "SystemDepartmentMapper.findVisible",
        parameters);
    if (!result.ok())
        co_return std::unexpected(failure_of(result));

    std::vector<std::int64_t> ids;
    ids.reserve(result.data.size());
    for (const auto& department : result.data)
        ids.push_back(department.dept_id);
    co_return ids;
}

} // namespace cnetboot::system
