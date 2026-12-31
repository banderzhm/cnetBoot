export module cnetboot.system.service.user_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.user_projection;
import cnetboot.system.dto.user_dto;
import cnetboot.system.domain.user_repository;

export namespace cnetboot::system {

/**
 * @brief Executes system-user use cases without exposing SQL or sessions.
 */
class user_service
{
public:
    explicit user_service(std::unique_ptr<user_repository> users);
    user_service(const user_service&) = delete;
    user_service(user_service&&) = delete;

    [[nodiscard]] auto get(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::optional<user_dto>, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto page(
        cnetboot::framework::pagination::page_request page,
        std::string_view user_name)
        -> cnetmod::task<std::expected<
            cnetboot::framework::pagination::page_result<user_dto>,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto create(sys_user user)
        -> cnetmod::task<std::expected<user_dto, cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto update(sys_user user)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto remove(std::int64_t user_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

private:
    std::unique_ptr<user_repository> users_;
};

} // namespace cnetboot::system
