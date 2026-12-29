export module cnetboot.system.service.login_history_service;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.system.domain.sys_login_history;

export namespace cnetboot::system {

class login_history_service
{
public:
    login_history_service(cnetmod::application::application_runtime& runtime,
        std::shared_ptr<cnetmod::application::managed_repository<sys_login_history>> history,
        std::string geolocation_endpoint) noexcept;

    [[nodiscard]] auto record(std::int64_t user_id, std::string username,
        std::string ip, std::string user_agent)
        -> cnetmod::task<std::expected<sys_login_history,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto recent(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::vector<sys_login_history>,
            cnetboot::framework::error::error_code>>;

private:
    cnetmod::application::application_runtime* runtime_;
    std::shared_ptr<cnetmod::application::managed_repository<sys_login_history>> history_;
    std::string geolocation_endpoint_;
};

[[nodiscard]] auto login_history_time(const sys_login_history& value) -> std::string;

} // namespace cnetboot::system
