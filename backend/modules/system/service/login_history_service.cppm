export module cnetboot.system.service.login_history_service;

import std;
import cnetboot.framework.integration.ip_geolocation;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.system.domain.sys_login_history;

export namespace cnetboot::system {

using location_lookup = std::function<
    cnetmod::task<cnetboot::framework::integration::ip_geolocation>(std::string_view, std::string_view)>;

class login_history_service
{
public:
    login_history_service(
        location_lookup lookup,
        std::shared_ptr<cnetmod::application::managed_repository<sys_login_history>> history,
        std::string geolocation_endpoint) noexcept;

    [[nodiscard]] auto record(
        std::int64_t user_id,
        std::string username,
        std::string ip,
        std::string user_agent)
        -> cnetmod::task<std::expected<sys_login_history, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto recent(std::int64_t user_id) -> cnetmod::task<
        std::expected<std::vector<sys_login_history>, cnetboot::framework::error::error_code>>;

private:
    location_lookup lookup_;
    std::shared_ptr<cnetmod::application::managed_repository<sys_login_history>> history_;
    std::string geolocation_endpoint_;
};

[[nodiscard]] auto login_history_time(const sys_login_history& value) -> std::string;

} // namespace cnetboot::system
