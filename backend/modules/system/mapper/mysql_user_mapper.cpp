module cnetboot.system.mapper.mysql_user_mapper;

import std;
import cnetboot.system.mapper.mapper_error;
import cnetmod.coro.task;
import cnetmod.orm;

namespace cnetboot::system {
namespace {

    constexpr std::string_view count_page_statement =
        "SystemUserMapper.countPage";
    constexpr std::string_view find_page_statement =
        "SystemUserMapper.findPage";

    [[nodiscard]] auto parameters_for(std::string_view user_name,
        std::size_t offset, std::size_t limit)
        -> cnetmod::orm::param_context
    {
        cnetmod::orm::param_context parameters;
        parameters.set("userName", std::string{user_name});
        parameters.set("offset", static_cast<std::uint64_t>(offset));
        parameters.set("limit", static_cast<std::uint64_t>(limit));
        return parameters;
    }

} // namespace

mysql_user_mapper::mysql_user_mapper(
    cnetmod::application::managed_repository<sys_user> users,
    std::shared_ptr<system_mapper_registry> registry)
    : users_(std::move(users)), registry_(std::move(registry))
{
    if (!registry_)
        throw std::invalid_argument("mapper registry is required");
}

auto mysql_user_mapper::find(std::int64_t id)
    -> cnetmod::task<std::expected<std::optional<sys_user>, std::string>>
{
    auto result = co_await users_.get_by_id(cnetmod::orm::param_value::from_int(id));
    if (!result.ok()) co_return std::unexpected{failure_of(result)};
    auto row = result.first();
    if (!row) co_return std::optional<sys_user>{};
    co_return std::optional<sys_user>{std::move(*row)};
}

auto mysql_user_mapper::find_page(std::size_t page_number, std::size_t page_size,
    std::string_view user_name)
    -> cnetmod::task<std::expected<user_query_page, std::string>>
{
    const auto registry = registry_->snapshot();
    if (!registry)
        co_return std::unexpected("system XML mapper registry is not ready");
    const auto offset = (page_number - 1) * page_size;
    auto parameters = parameters_for(user_name, offset, page_size);
    auto count = co_await users_.select_xml_as<user_count_row>(
        *registry, count_page_statement, parameters);
    if (!count.ok())
        co_return std::unexpected(failure_of(count));
    auto rows = co_await users_.select_xml_as<user_list_row>(
        *registry, find_page_statement, parameters);
    if (!rows.ok())
        co_return std::unexpected(failure_of(rows));
    co_return user_query_page{.rows = std::move(rows.data),
        .total = count.data.empty()
            ? 0U
            : static_cast<std::size_t>(count.data.front().total)};
}

auto mysql_user_mapper::create(sys_user& user)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto result = co_await users_.save(user);
    if (!result.ok()) co_return std::unexpected{failure_of(result)};
    co_return {};
}

auto mysql_user_mapper::update(sys_user& user)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto result = co_await users_.update_by_id(user);
    if (!result.ok()) co_return std::unexpected{failure_of(result)};
    co_return {};
}

auto mysql_user_mapper::remove(std::int64_t id)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto result = co_await users_.remove_by_id(cnetmod::orm::param_value::from_int(id));
    if (!result.ok()) co_return std::unexpected{failure_of(result)};
    co_return {};
}

} // namespace cnetboot::system
