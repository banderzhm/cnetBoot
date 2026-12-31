export module cnetboot.system.service.permission_service;

import std;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.domain.sys_role;
import cnetboot.system.mapper.role_mapper;
import cnetboot.system.mapper.menu_mapper;
import cnetboot.system.mapper.department_access_mapper;

export namespace cnetboot::system {

struct principal_authorization
{
    authorization_dto authorization;
    cnetmod::orm::data_permission_scope data_permission;
};

/** Builds current role/menu grants and ORM visibility from database state. */
class permission_service
{
public:
    permission_service(
        std::shared_ptr<role_mapper> roles,
        std::shared_ptr<menu_mapper> menus,
        std::shared_ptr<department_access_mapper> departments);

    [[nodiscard]] auto authorization(std::int64_t user_id)
        -> cnetmod::task<std::expected<authorization_dto, cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto principal(std::int64_t user_id, std::int64_t department_id)
        -> cnetmod::task<std::expected<principal_authorization, cnetboot::framework::error::error_code>>;

private:
    struct snapshot
    {
        authorization_dto authorization;
        std::vector<sys_role> roles;
    };

    std::shared_ptr<role_mapper> roles_;
    std::shared_ptr<menu_mapper> menus_;
    std::shared_ptr<department_access_mapper> departments_;

    [[nodiscard]] auto load(std::int64_t user_id)
        -> cnetmod::task<std::expected<snapshot, cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto visible_departments(
        const std::vector<std::int64_t>& roots,
        department_selection selection)
        -> cnetmod::task<std::expected<std::vector<std::int64_t>, cnetboot::framework::error::error_code>>;
};

} // namespace cnetboot::system
