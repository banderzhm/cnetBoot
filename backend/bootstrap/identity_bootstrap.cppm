module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.bootstrap.identity;

export import cnetboot.bootstrap.kernel;
export import cnetboot.bootstrap.module_bindings;

import std;
import cnetboot.system.service.session_inspection_service;
import cnetboot.system.service.login_history_service;
import cnetboot.framework.security.jwt_security;
import cnetboot.system.service.permission_service;
import cnetboot.system.mapper.mysql_role_mapper;
import cnetboot.system.mapper.mysql_menu_mapper;
import cnetboot.system.mapper.mysql_department_access_mapper;
import cnetmod.application;
import cnetmod.json;
import cnetboot.system.service.login_guard;

export namespace cnetboot::bootstrap {

struct identity_options
{
    cnetboot::system::login_protection_options login;
    std::int64_t principal_cache_seconds{30};
    std::string ip_geolocation_endpoint;
    std::string default_registration_role{"consumer"};
    std::string guest_email_domain{"@guest.local"};
};

class identity_module final : public module<
                                  identity_module,
                                  inject<
                                      system::session_inspection_service,
                                      security::jwt_session_store,
                                      system::login_history_service>,
                                  inject<
                                      system::permission_service,
                                      system::mysql_role_mapper,
                                      system::mysql_menu_mapper,
                                      system::mysql_department_access_mapper>>
{
public:
    static constexpr bool needs_business_platform = true;
    static constexpr std::string_view module_name{"identity"};
    void configure_options(cnetmod::application::options_registry& options) override;
    [[nodiscard]] static auto configure_components(cnetmod::application::registration_context& context)
        -> std::expected<void, std::string>;
    [[nodiscard]] static auto prepare(cnetmod::application::composition_context& context)
        -> std::expected<void, std::string>;
    static void bind(module_builder& module);
};

} // namespace cnetboot::bootstrap

CNETMOD_JSON(
    cnetboot::bootstrap::identity_options,
    CNETMOD_JSON_FIELD(login),
    CNETMOD_JSON_FIELD(principal_cache_seconds),
    CNETMOD_JSON_FIELD(ip_geolocation_endpoint),
    CNETMOD_JSON_FIELD(default_registration_role),
    CNETMOD_JSON_FIELD(guest_email_domain))
