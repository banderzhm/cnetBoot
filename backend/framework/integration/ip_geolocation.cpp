module cnetboot.framework.integration.ip_geolocation;

import std;
import cnetmod.application;
import cnetmod.coro;
import cnetmod.json;
import cnetmod.protocol.http;

namespace cnetboot::framework::integration {
namespace {

[[nodiscard]] auto bounded(std::string_view value, std::size_t size) -> std::string
{
    return std::string{value.substr(0, std::min(value.size(), size))};
}

[[nodiscard]] auto private_address(std::string_view ip) -> bool
{
    constexpr std::array non_geolocatable{
        std::string_view{"::1"}, std::string_view{"0.0.0.0"}};
    if (ip.empty() || std::ranges::contains(non_geolocatable, ip) ||
        ip.starts_with("127.") || ip.starts_with("10.") ||
        ip.starts_with("192.168.") || ip.starts_with("169.254.") ||
        ip.starts_with("fc") || ip.starts_with("fd") || ip.starts_with("fe80:"))
        return true;
    if (!ip.starts_with("172."))
        return false;
    const auto second_end = ip.find('.', 4);
    if (second_end == std::string_view::npos)
        return false;
    int second{};
    const auto parsed = std::from_chars(ip.data() + 4, ip.data() + second_end, second);
    return parsed.ec == std::errc{} && parsed.ptr == ip.data() + second_end &&
        second >= 16 && second <= 31;
}

[[nodiscard]] auto text(const cnetmod::json::document& source, std::string_view name)
    -> std::string
{
    const auto key = std::string{name};
    if (!source.is_object() || !source.contains(key) || source.at(key).is_null())
        return {};
    const auto& value = source.at(key);
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_number_integer())
        return std::to_string(value.get<std::int64_t>());
    if (value.is_number_unsigned())
        return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_float())
        return std::format("{:.6f}", value.get<double>());
    return {};
}

[[nodiscard]] auto nested(const cnetmod::json::document& source, std::string_view name)
    -> const cnetmod::json::document*
{
    const auto key = std::string{name};
    if (!source.is_object() || !source.contains(key))
        return nullptr;
    const auto& value = source.at(key);
    return value.is_object() ? &value : nullptr;
}

[[nodiscard]] auto format_location(const ip_geolocation& value) -> std::string
{
    std::vector<std::string> parts;
    for (const auto* part : {&value.country, &value.region, &value.city, &value.district})
        if (!part->empty() && std::ranges::find(parts, *part) == parts.end())
            parts.push_back(*part);
    std::string result;
    for (const auto& part : parts)
    {
        if (!result.empty())
            result += " ";
        result += part;
    }
    return result;
}

} // namespace

auto resolve_ip_geolocation(
    cnetmod::application::application_runtime& runtime,
    std::string_view endpoint,
    std::string_view ip) -> cnetmod::task<ip_geolocation>
{
    ip_geolocation result;
    if (private_address(ip))
    {
        result.location_text = "private";
        result.status = "private";
        result.message = "private or reserved address";
        co_return result;
    }

    cnetmod::cancel_token cancellation;
    auto base = std::string{endpoint};
    while (base.ends_with('/'))
        base.pop_back();
    const auto url = std::format("{}/{}?lang=zh-CN", base, ip);
    auto response = co_await runtime.executor().with_timeout(
        std::chrono::milliseconds{2500},
        runtime.rest().get(url, {}, cancellation),
        cancellation);
    if (!response || response->status_code() < 200 || response->status_code() >= 300)
    {
        result.status = "unavailable";
        result.message = response
            ? std::format("HTTP {}", response->status_code())
            : response.error().message();
        co_return result;
    }
    auto parsed = cnetmod::json::parse_document(response->body());
    if (!parsed || !parsed->is_object())
    {
        result.status = "unavailable";
        result.message = "invalid geolocation response";
        co_return result;
    }
    if (parsed->contains("success") && parsed->at("success").is_boolean() &&
        !parsed->at("success").get<bool>())
    {
        result.status = "unavailable";
        result.message = bounded(text(*parsed, "message"), 255);
        co_return result;
    }

    result.ip_type = bounded(text(*parsed, "type"), 16);
    result.continent = bounded(text(*parsed, "continent"), 64);
    result.continent_code = bounded(text(*parsed, "continent_code"), 8);
    result.country = bounded(text(*parsed, "country"), 64);
    result.country_code = bounded(text(*parsed, "country_code"), 8);
    result.region = bounded(text(*parsed, "region"), 128);
    result.region_code = bounded(text(*parsed, "region_code"), 32);
    result.city = bounded(text(*parsed, "city"), 128);
    result.postal_code = bounded(text(*parsed, "postal"), 32);
    result.latitude = bounded(text(*parsed, "latitude"), 32);
    result.longitude = bounded(text(*parsed, "longitude"), 32);
    result.capital = bounded(text(*parsed, "capital"), 128);
    if (const auto* connection = nested(*parsed, "connection"))
    {
        result.asn = bounded(text(*connection, "asn"), 32);
        result.organization = bounded(text(*connection, "org"), 255);
        result.isp = bounded(text(*connection, "isp"), 255);
        result.domain = bounded(text(*connection, "domain"), 255);
    }
    if (const auto* timezone = nested(*parsed, "timezone"))
    {
        result.timezone_id = bounded(text(*timezone, "id"), 64);
        result.timezone_abbr = bounded(text(*timezone, "abbr"), 16);
        result.timezone_utc = bounded(text(*timezone, "utc"), 16);
    }
    result.location_text = bounded(format_location(result), 512);
    result.status = "resolved";
    co_return result;
}

} // namespace cnetboot::framework::integration
