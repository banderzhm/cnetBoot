export module cnetboot.system.mapper.mysql_user_mapper;

import std;
import cnetboot.system.mapper.user_mapper;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.user_projection;
import cnetboot.system.mapper.system_mapper_registry;
import cnetmod.orm;

export namespace cnetboot::system {

/**
 * @brief Strongly typed user queries backed by the system XML registry.
 */
class mysql_user_mapper final : public user_mapper
{
public:
    mysql_user_mapper(
        cnetmod::application::managed_repository<sys_user> users,
        std::shared_ptr<system_mapper_registry> registry);

    [[nodiscard]] auto find_page(std::size_t page_number, std::size_t page_size, std::string_view user_name)
        -> cnetmod::task<std::expected<user_query_page, std::string>> override;

    [[nodiscard]] auto find(std::int64_t id)
        -> cnetmod::task<std::expected<std::optional<sys_user>, std::string>> override;
    [[nodiscard]] auto create(sys_user& user) -> cnetmod::task<std::expected<void, std::string>> override;
    [[nodiscard]] auto update(sys_user& user) -> cnetmod::task<std::expected<void, std::string>> override;
    [[nodiscard]] auto remove(std::int64_t id) -> cnetmod::task<std::expected<void, std::string>> override;

private:
    cnetmod::application::managed_repository<sys_user> users_;
    std::shared_ptr<system_mapper_registry> registry_;
};

} // namespace cnetboot::system
