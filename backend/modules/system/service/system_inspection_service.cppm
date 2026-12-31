export module cnetboot.system.service.system_inspection_service;

import std;
import cnetboot.system.dto.inspection_dto;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.audit.record;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.system.domain.sys_menu;

export namespace cnetboot::system {

class system_inspection_service
{
public:
    system_inspection_service(
        cnetmod::application::managed_repository<sys_menu> menus,
        cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs);

    [[nodiscard]] auto permissions()
        -> cnetmod::task<std::expected<std::vector<admin_permission>, framework::error::error_code>>;
    [[nodiscard]] auto permission_tree()
        -> cnetmod::task<std::expected<std::vector<admin_permission_tree>, framework::error::error_code>>;
    [[nodiscard]] auto audit_page(framework::pagination::page_request page, audit_filter filters)
        -> cnetmod::task<std::expected<audit_page_response, framework::error::error_code>>;

private:
    auto load_menus()
        -> cnetmod::task<std::expected<std::vector<sys_menu>, framework::error::error_code>>;

    cnetmod::application::managed_repository<sys_menu> menus_;
    cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs_;
};

} // namespace cnetboot::system
