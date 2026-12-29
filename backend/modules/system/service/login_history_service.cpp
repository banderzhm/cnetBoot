module cnetboot.system.service.login_history_service;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.framework.integration.ip_geolocation;
import cnetboot.framework.time;
import cnetboot.system.domain.sys_login_history;
import cnetboot.system.service.failure;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;
constexpr std::size_t retained_login_count{10};

[[nodiscard]] auto bounded(std::string_view value, std::size_t size) -> std::string
{
    return std::string{value.substr(0, std::min(value.size(), size))};
}

void copy_location(sys_login_history& target, const sys_login_history& source)
{
    target.ip_type = source.ip_type;
    target.continent = source.continent;
    target.continent_code = source.continent_code;
    target.country = source.country;
    target.country_code = source.country_code;
    target.region = source.region;
    target.region_code = source.region_code;
    target.city = source.city;
    target.district = source.district;
    target.postal_code = source.postal_code;
    target.latitude = source.latitude;
    target.longitude = source.longitude;
    target.capital = source.capital;
    target.asn = source.asn;
    target.organization = source.organization;
    target.isp = source.isp;
    target.domain = source.domain;
    target.timezone_id = source.timezone_id;
    target.timezone_abbr = source.timezone_abbr;
    target.timezone_utc = source.timezone_utc;
    target.location_text = source.location_text;
    target.lookup_status = source.lookup_status;
    target.lookup_message = source.lookup_message;
}

void apply_location(sys_login_history& row,
    const cnetboot::framework::integration::ip_geolocation& value)
{
    row.ip_type = value.ip_type;
    row.continent = value.continent;
    row.continent_code = value.continent_code;
    row.country = value.country;
    row.country_code = value.country_code;
    row.region = value.region;
    row.region_code = value.region_code;
    row.city = value.city;
    row.district = value.district;
    row.postal_code = value.postal_code;
    row.latitude = value.latitude;
    row.longitude = value.longitude;
    row.capital = value.capital;
    row.asn = value.asn;
    row.organization = value.organization;
    row.isp = value.isp;
    row.domain = value.domain;
    row.timezone_id = value.timezone_id;
    row.timezone_abbr = value.timezone_abbr;
    row.timezone_utc = value.timezone_utc;
    row.location_text = value.location_text;
    row.lookup_status = value.status;
    row.lookup_message = value.message;
}

} // namespace

login_history_service::login_history_service(
    cnetmod::application::application_runtime& runtime,
    std::shared_ptr<cnetmod::application::managed_repository<sys_login_history>> history,
    std::string geolocation_endpoint) noexcept
    : runtime_{&runtime},
      history_{std::move(history)},
      geolocation_endpoint_{std::move(geolocation_endpoint)}
{
}

auto login_history_service::record(std::int64_t user_id, std::string username,
    std::string ip, std::string user_agent)
    -> cnetmod::task<std::expected<sys_login_history, error_code>>
{
    sys_login_history row{
        .user_id = user_id,
        .username = bounded(username, 64),
        .ip = bounded(ip, 45),
        .user_agent = bounded(user_agent, 512),
    };

    cnetmod::orm::query_wrapper<sys_login_history> cached;
    cached.eq(&sys_login_history::ip, row.ip)
        .eq(&sys_login_history::lookup_status, std::string{"resolved"})
        .order_by_desc(&sys_login_history::id)
        .limit(1);
    auto previous = co_await history_->list(cached);
    if (previous.ok() && !previous.data.empty())
    {
        copy_location(row, previous.data.front());
    }
    else if (!geolocation_endpoint_.empty())
    {
        auto location = co_await cnetboot::framework::integration::resolve_ip_geolocation(
            *runtime_, geolocation_endpoint_, row.ip);
        apply_location(row, location);
    }

    auto inserted = co_await history_->save(row);
    if (!inserted.ok())
        co_return std::unexpected{storage_failure("login history", inserted)};

    cnetmod::orm::query_wrapper<sys_login_history> overflow;
    overflow.eq(&sys_login_history::user_id, user_id).order_by_desc(&sys_login_history::id);
    auto rows = co_await history_->list(overflow);
    if (rows.ok())
    {
        for (std::size_t index = retained_login_count; index < rows.data.size(); ++index)
            (void)co_await history_->remove_by_id(
                cnetmod::orm::param_value::from_int(rows.data[index].id));
    }
    co_return row;
}

auto login_history_service::recent(std::int64_t user_id)
    -> cnetmod::task<std::expected<std::vector<sys_login_history>, error_code>>
{
    cnetmod::orm::query_wrapper<sys_login_history> query;
    query.eq(&sys_login_history::user_id, user_id)
        .order_by_desc(&sys_login_history::id)
        .limit(retained_login_count);
    auto result = co_await history_->list(query);
    if (!result.ok())
        co_return std::unexpected{storage_failure("login history", result)};
    co_return std::move(result.data);
}

auto login_history_time(const sys_login_history& value) -> std::string
{
    const auto seconds = cnetmod::database::unix_seconds_from_datetime(value.login_at).value_or(0);
    return cnetboot::framework::iso8601_utc(seconds);
}

} // namespace cnetboot::system
