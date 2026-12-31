export module cnetboot.system.mapper.department_access_mapper;

import std;
import cnetmod.coro.task;

export namespace cnetboot::system {

enum class department_selection
{
    exact,
    subtree
};

class department_access_mapper
{
public:
    virtual ~department_access_mapper() = default;
    [[nodiscard]] virtual auto assigned_departments(const std::vector<std::int64_t>& role_ids)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> = 0;
    [[nodiscard]] virtual auto visible_departments(
        const std::vector<std::int64_t>& roots,
        department_selection selection)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> = 0;
};

} // namespace cnetboot::system
