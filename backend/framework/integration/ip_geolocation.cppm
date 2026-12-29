/**
 * @brief Best-effort public IP geolocation lookup over outbound HTTP.
 */
export module cnetboot.framework.integration.ip_geolocation;

import std;
import cnetmod.application;
import cnetmod.coro.task;

export namespace cnetboot::framework::integration {

struct ip_geolocation
{
    std::string ip_type;
    std::string continent;
    std::string continent_code;
    std::string country;
    std::string country_code;
    std::string region;
    std::string region_code;
    std::string city;
    std::string district;
    std::string postal_code;
    std::string latitude;
    std::string longitude;
    std::string capital;
    std::string asn;
    std::string organization;
    std::string isp;
    std::string domain;
    std::string timezone_id;
    std::string timezone_abbr;
    std::string timezone_utc;
    std::string location_text;
    std::string status{"unavailable"};
    std::string message;
};

[[nodiscard]] auto resolve_ip_geolocation(
    cnetmod::application::application_runtime& runtime,
    std::string_view endpoint,
    std::string_view ip) -> cnetmod::task<ip_geolocation>;

} // namespace cnetboot::framework::integration
