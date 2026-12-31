export module cnetboot.system.domain.permission_queries;

import std;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_role;
import cnetboot.system.domain.sys_menu;

export namespace cnetboot::system {

class role_reader
{
public:
    virtual ~role_reader() = default;
    [[nodiscard]] virtual auto find_by_user_id(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::vector<sys_role>, std::string>> = 0;
};

class menu_reader
{
public:
    virtual ~menu_reader() = default;
    [[nodiscard]] virtual auto find_by_role_ids(
        std::span<const std::int64_t> role_ids)
        -> cnetmod::task<std::expected<std::vector<sys_menu>, std::string>> = 0;
};

enum class department_selection { exact, subtree };

class department_access_reader
{
public:
    virtual ~department_access_reader() = default;
    [[nodiscard]] virtual auto assigned_departments(const std::vector<std::int64_t>& role_ids)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> = 0;
    [[nodiscard]] virtual auto visible_departments(const std::vector<std::int64_t>& roots,
        department_selection selection)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, std::string>> = 0;
};

} // namespace cnetboot::system
