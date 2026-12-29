export module cnetboot.system.service.system_inspection_service;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.audit.record;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.system.domain.sys_menu;

export namespace cnetboot::system {

[[nodiscard]] auto audit_created_at(
    const cnetboot::framework::audit_log_record& value) -> std::string;

class system_inspection_service
{
public:
    system_inspection_service(
        cnetmod::application::managed_repository<sys_menu> menus,
        cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs);

    [[nodiscard]] auto permissions()
        -> cnetmod::task<std::expected<std::vector<sys_menu>,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto audit_page(
        cnetboot::framework::pagination::page_request page,
        std::optional<std::int64_t> user_id, std::string_view action,
        std::string_view resource)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<
                cnetboot::framework::audit_log_record>,
            cnetboot::framework::error::error_code>>;

private:
    cnetmod::application::managed_repository<sys_menu> menus_;
    cnetmod::application::managed_repository<cnetboot::framework::audit_log_record> audit_logs_;
};

} // namespace cnetboot::system
