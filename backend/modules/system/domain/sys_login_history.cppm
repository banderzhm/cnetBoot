module;

#include <cnetmod/orm.hpp>

export module cnetboot.system.domain.sys_login_history;

import std;
import cnetmod.orm;

export namespace cnetboot::system {

struct sys_login_history
{
    std::int64_t id{};
    std::int64_t user_id{};
    std::string username;
    std::string ip;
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
    std::string lookup_status;
    std::string lookup_message;
    std::string user_agent;
    cnetmod::orm::calendar_datetime login_at{};
};

} // namespace cnetboot::system

CNETMOD_MODEL(
    cnetboot::system::sys_login_history,
    "sys_login_history",
    CNETMOD_FIELD(id, "id", bigint, PK | AUTO_INC),
    CNETMOD_FIELD(user_id, "user_id", bigint),
    CNETMOD_FIELD(username, "username", varchar),
    CNETMOD_FIELD(ip, "ip", varchar),
    CNETMOD_FIELD(ip_type, "ip_type", varchar),
    CNETMOD_FIELD(continent, "continent", varchar),
    CNETMOD_FIELD(continent_code, "continent_code", varchar),
    CNETMOD_FIELD(country, "country", varchar),
    CNETMOD_FIELD(country_code, "country_code", varchar),
    CNETMOD_FIELD(region, "region", varchar),
    CNETMOD_FIELD(region_code, "region_code", varchar),
    CNETMOD_FIELD(city, "city", varchar),
    CNETMOD_FIELD(district, "district", varchar),
    CNETMOD_FIELD(postal_code, "postal_code", varchar),
    CNETMOD_FIELD(latitude, "latitude", varchar),
    CNETMOD_FIELD(longitude, "longitude", varchar),
    CNETMOD_FIELD(capital, "capital", varchar),
    CNETMOD_FIELD(asn, "asn", varchar),
    CNETMOD_FIELD(organization, "organization", varchar),
    CNETMOD_FIELD(isp, "isp", varchar),
    CNETMOD_FIELD(domain, "domain", varchar),
    CNETMOD_FIELD(timezone_id, "timezone_id", varchar),
    CNETMOD_FIELD(timezone_abbr, "timezone_abbr", varchar),
    CNETMOD_FIELD(timezone_utc, "timezone_utc", varchar),
    CNETMOD_FIELD(location_text, "location_text", varchar),
    CNETMOD_FIELD(lookup_status, "lookup_status", varchar),
    CNETMOD_FIELD(lookup_message, "lookup_message", varchar),
    CNETMOD_FIELD(user_agent, "user_agent", varchar),
    CNETMOD_FIELD(login_at, "login_at", datetime, FILL_INSERT))
