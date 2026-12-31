module;

#include <cnetmod/orm.hpp>

export module cnetboot.framework.feature_flags.record;

import std;
import cnetmod.orm;

export namespace cnetboot::framework::feature_flags {

// Read projection of the global rollout configuration in V007.
struct feature_flag_record
{
    std::string flag_key;
    int enabled{};
    int rollout_percentage{};
    std::string tenant_allowlist;
    std::string user_allowlist;
};

} // namespace cnetboot::framework::feature_flags

CNETMOD_MODEL(
    cnetboot::framework::feature_flags::feature_flag_record,
    "sys_feature_flag",
    CNETMOD_FIELD(flag_key, "flag_key", varchar, PK),
    CNETMOD_FIELD(enabled, "enabled", tinyint),
    CNETMOD_FIELD(rollout_percentage, "rollout_percentage", int_),
    CNETMOD_FIELD(tenant_allowlist, "tenant_allowlist", text),
    CNETMOD_FIELD(user_allowlist, "user_allowlist", text))
