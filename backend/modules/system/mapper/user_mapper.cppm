export module cnetboot.system.mapper.user_mapper;

import std;
import cnetmod.coro.task;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.user_projection;

export namespace cnetboot::system {

struct user_query_page
{
    std::vector<user_list_row> rows;
    std::size_t total{};
};

class user_mapper
{
public:
    virtual ~user_mapper() = default;
    [[nodiscard]] virtual auto find_page(
        std::size_t page_number,
        std::size_t page_size,
        std::string_view user_name) -> cnetmod::task<std::expected<user_query_page, std::string>> = 0;

    [[nodiscard]] virtual auto find(std::int64_t id)
        -> cnetmod::task<std::expected<std::optional<sys_user>, std::string>> = 0;
    [[nodiscard]] virtual auto create(sys_user& user)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
    [[nodiscard]] virtual auto update(sys_user& user)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
    [[nodiscard]] virtual auto remove(std::int64_t id)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

} // namespace cnetboot::system
