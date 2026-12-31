
module cnetboot.bootstrap.identity;

import std;
import cnetboot.framework.integration.ip_geolocation;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.orm;
import cnetmod.protocol.http;
import cnetmod.protocol.redis;
import cnetmod.security.jwt;
import cnetmod.security.password;
import cnetboot.framework.audit.record;
import cnetboot.framework.error;
import cnetboot.framework.security.authorization;
import cnetboot.framework.security.current_user;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.openapi;
import cnetboot.system.controller.auth_controller;
import cnetboot.system.controller.authorization_controller;
import cnetboot.system.controller.role_controller;
import cnetboot.system.controller.system_inspection_controller;
import cnetboot.system.controller.user_controller;
import cnetboot.system.domain.sys_dept;
import cnetboot.system.domain.sys_login_history;
import cnetboot.system.domain.sys_menu;
import cnetboot.system.domain.sys_role;
import cnetboot.system.domain.sys_role_dept;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.sys_user_role;
import cnetboot.system.mapper.menu;
import cnetboot.system.mapper.registry;
import cnetboot.system.mapper.role;
import cnetboot.system.service.authorization_service;
import cnetboot.system.service.auth_service;
import cnetboot.system.service.login_guard;
import cnetboot.system.service.login_history_service;
import cnetboot.system.service.role_service;
import cnetboot.system.service.system_inspection_service;
import cnetboot.system.service.user_service;

namespace cnetboot::bootstrap {
namespace {

    namespace application = cnetmod::application;
    namespace system = cnetboot::system;
    using error_code = cnetboot::framework::error::error_code;

    constexpr std::string_view identity_section{"identity"};

    constexpr std::string_view identity_store{"identity"};

    struct decoy_password
    {
        std::string encoded;
    };

    class principal_loader_fn
    {
    public:
        principal_loader_fn(
            std::shared_ptr<application::managed_repository<system::sys_user>> users,
            std::shared_ptr<system::authorization_service> authorization) noexcept
            : users_{std::move(users)},
              authorization_{std::move(authorization)}
        {
        }

        [[nodiscard]] auto operator()(std::int64_t id) const
            -> cnetmod::task<std::expected<security::authenticated_context, error_code>>
        {
            return load(users_, authorization_, id);
        }

    private:
        [[nodiscard]] static auto load(
            std::shared_ptr<application::managed_repository<system::sys_user>> users,
            std::shared_ptr<system::authorization_service> authorization,
            std::int64_t id)
            -> cnetmod::task<std::expected<security::authenticated_context, error_code>>
        {
            auto result = co_await users->get_by_id(cnetmod::orm::param_value::from_int(id));
            if (!result.ok())
                co_return std::unexpected(error_code::upstream_unavailable);

            auto user = result.first();
            if (!user || user->deleted != 0)
                co_return std::unexpected(error_code::auth_token_invalid);
            if (user->status != 0)
                co_return std::unexpected(error_code::auth_account_disabled);

            auto principal = co_await authorization->principal(id, user->dept_id);
            if (!principal)
                co_return std::unexpected(principal.error());

            security::current_user current{
                .id = id,
                .department_id = user->dept_id,
                .username = std::move(user->user_name),
                .permissions = std::move(principal->authorization.permissions),
            };
            for (const auto& role : principal->authorization.roles)
            {
                current.roles.push_back(role.key);
                if (role.key == "admin")
                    current.entitlement_exempt = true;
            }
            co_return security::authenticated_context{
                .user = std::move(current),
                .data_permission = std::move(principal->data_permission),
            };
        }

        std::shared_ptr<application::managed_repository<system::sys_user>> users_;
        std::shared_ptr<system::authorization_service> authorization_;
    };

    /** Resolves one data-permission-bound user service for a request. */
    class user_service_resolver_fn
    {
    public:
        user_service_resolver_fn(
            application::repository_factory<system::sys_user>& users,
            std::shared_ptr<system::user_service_factory> services) noexcept
            : users_{&users}, services_{std::move(services)}
        {
        }

        [[nodiscard]] auto operator()(
            const cnetmod::http::request_context& request) const
            -> std::expected<std::unique_ptr<system::user_service>, error_code>
        {
            auto users = users_->for_request(request);
            if (!users)
                return std::unexpected{error_code::upstream_unavailable};
            return services_->make(std::move(*users));
        }

    private:
        application::repository_factory<system::sys_user>* users_;
        std::shared_ptr<system::user_service_factory> services_;
    };

    [[nodiscard]] auto validate_identity_options(const identity_options& options)
        -> std::expected<void, std::string>
    {
        if (options.principal_cache_seconds < 0)
            return std::unexpected{std::string{"principal_cache_seconds must not be negative"}};
        return system::validate_login_protection(options.login);
    }

    struct identity_bindings
    {
        system::auth_route_dependencies auth;
        system::user_service_resolver users;
        system::role_service_resolver roles;
        system::system_inspection_service_resolver inspection;
        std::shared_ptr<cnetboot::security::jwt_session_store> sessions;
        std::shared_ptr<system::login_history_service> login_history;
        std::vector<system::system_runtime_setting> settings;
        std::shared_ptr<system::authorization_service> authorization;
    };

    void bind_identity_routes(cnetmod::http::router& routes, identity_bindings deps,
        cnetboot::framework::web::route_mode mode = cnetboot::framework::web::route_mode::live)
    {
        auto openapi = deps.auth.openapi;
        if (mode == cnetboot::framework::web::route_mode::contract)
        {
            auto unavailable = [](const cnetmod::http::request_context&) {
                return std::unexpected{error_code::upstream_unavailable};
            };
            deps.users = unavailable;
            deps.roles = unavailable;
            deps.inspection = unavailable;
            system::detail::declare_auth_handlers(routes, std::move(deps.auth));
        }
        else
            system::declare_auth_routes(routes, std::move(deps.auth));
        system::declare_user_routes(routes, std::move(deps.users), openapi);
        system::declare_role_routes(routes, std::move(deps.roles), openapi);
        system::declare_system_inspection_routes(routes, std::move(deps.inspection),
            std::move(deps.sessions), std::move(deps.login_history), std::move(deps.settings), openapi);
        system::declare_authorization_routes(routes, std::move(deps.authorization), openapi);
    }
} // namespace

auto identity_module::name() const -> std::string_view
{
    return "identity";
}

void identity_module::configure_options(application::options_registry& options)
{
    options.section<identity_options>(std::string{identity_section})
        .validate(validate_identity_options);
}

auto identity_module::register_components(application::registration_context& context)
    -> std::expected<void, std::string>
{
    const auto options = context.options.current<identity_options>(identity_section);
    const auto& jwt = context.configuration.security.jwt;

    auto statements = std::make_shared<system::system_mapper_registry>();
    context.manage(statements);
    context.components.instance(std::move(statements));

    application::add_repository<system::sys_user>(context.components, primary_source());
    application::add_repository<system::sys_role>(context.components, primary_source());
    application::add_repository<system::sys_menu>(context.components, primary_source());
    application::add_repository<system::sys_role_dept>(context.components,
        primary_source());
    application::add_repository<system::sys_dept>(context.components, primary_source());
    application::add_repository<system::sys_user_role>(context.components, primary_source());
    application::add_repository<system::sys_login_history>(context.components, primary_source());

    context.components.singleton<system::role_mapper>(
        [](application::component_resolver& resolver)
        {
            return std::make_shared<system::role_mapper>(
                owned_repository<system::sys_role>(resolver),
                resolver.shared<system::system_mapper_registry>());
        });
    context.components.singleton<system::menu_mapper>(
        [](application::component_resolver& resolver)
        {
            return std::make_shared<system::menu_mapper>(
                owned_repository<system::sys_menu>(resolver),
                resolver.shared<system::system_mapper_registry>());
        });
    context.components.singleton<system::authorization_service>(
        [](application::component_resolver& resolver)
        {
            return std::make_shared<system::authorization_service>(
                resolver.shared<system::role_mapper>(),
                resolver.shared<system::menu_mapper>(),
                owned_repository<system::sys_role_dept>(resolver),
                owned_repository<system::sys_dept>(resolver),
                resolver.shared<system::system_mapper_registry>());
        });
    default_service<system::user_service_factory, system::system_mapper_registry>(context.components);

    context.components.singleton<cnetmod::redis::redis_template>(
        std::string{identity_store},
        [](application::component_resolver& resolver)
        {
            return std::make_shared<cnetmod::redis::redis_template>(
                resolver.get<application::redis_service>(session_cache).make_template());
        });
    context.components.singleton<security::jwt_session_store>(
        [idle = std::chrono::seconds{jwt.session_idle_seconds}](
            application::component_resolver& resolver)
        {
            return std::make_shared<security::jwt_session_store>(
                resolver.shared<cnetmod::redis::redis_template>(identity_store), idle);
        });
    context.components.singleton<system::login_guard>(
        [login = options->login](application::component_resolver& resolver)
        {
            return std::make_shared<system::login_guard>(
                resolver.shared<cnetmod::redis::redis_template>(identity_store), login);
        });
    context.components.singleton<decoy_password>(
        [](application::component_resolver&)
        {

            auto encoded = cnetmod::security::hash_password(
                cnetmod::security::generate_secure_token(32));
            if (!encoded)
                throw std::system_error{encoded.error(), "decoy password hash"};
            return decoy_password{.encoded = std::move(*encoded)};
        });
    return {};
}

auto identity_module::compose(application::composition_context& context)
    -> std::expected<void, std::string>
{
    const auto& components = context.components;
    const auto options = components
                             .get<application::options_monitor<identity_options>>(
                                 identity_section)
                             .current();
    std::shared_ptr<const cnetboot::framework::web::edge_options> edge;
    try
    {
        edge = components
                   .get<application::options_monitor<
                       cnetboot::framework::web::edge_options>>(
                       cnetboot::framework::web::edge_section_name)
                   .current();
    }
    catch (...)
    {
        edge = std::make_shared<const cnetboot::framework::web::edge_options>(
            cnetboot::framework::web::edge_options{
                .trusted_proxies = {"127.0.0.1"},
            });
    }
    auto users = components.shared<application::managed_repository<system::sys_user>>();
    auto authorization = components.shared<system::authorization_service>();
    auto sessions = components.shared<security::jwt_session_store>();
    auto login_history = std::make_shared<system::login_history_service>(
        [&runtime = context.runtime](std::string_view endpoint, std::string_view ip) {
            return cnetboot::framework::integration::resolve_ip_geolocation(runtime, endpoint, ip);
        },
        components.shared<application::managed_repository<system::sys_login_history>>(),
        options->ip_geolocation_endpoint);

    context.middleware.push_back(security::jwt_security(security::jwt_security_options{
        .settings = &context.configuration.security.jwt,
        .executor = &context.runtime.executor(),
        .sessions = sessions,
        .load_principal = principal_loader_fn{users, authorization},
        .trusted_proxies = edge->trusted_proxies,
        .principal_cache_ttl = std::chrono::seconds{options->principal_cache_seconds},
    }));
    context.middleware.push_back(security::authorization_middleware());

    auto openapi = components.shared<cnetboot::framework::web::openapi_builder>();
    auto authentication = std::make_shared<system::auth_service>(
        system::auth_dependencies{context.runtime.executor(), context.configuration.security.jwt,
            [&runtime = context.runtime](std::string name, application::supervised_task task) {
                application::recovery_policy once;
                once.budget = std::chrono::milliseconds::zero();
                return runtime.spawn_managed(std::move(name), std::move(task), once, false);
            }}, users, sessions, components.shared<system::login_guard>(),
        components.get<decoy_password>().encoded, login_history,
        system::auth_service_options{
            .default_registration_role = options->default_registration_role,
            .guest_email_domain = options->guest_email_domain,
        });
    identity_bindings bindings;
    bindings.auth = {.service = std::move(authentication), .edge = edge, .openapi = openapi};
    bindings.users = user_service_resolver_fn{
        components.get<application::repository_factory<system::sys_user>>(),
        components.shared<system::user_service_factory>()};
    auto& roles_factory = components.get<application::repository_factory<system::sys_role>>();
    auto& user_roles_factory = components.get<application::repository_factory<system::sys_user_role>>();
    auto& role_depts_factory = components.get<application::repository_factory<system::sys_role_dept>>();
    bindings.roles =
        [&roles_factory, &user_roles_factory, &role_depts_factory](
            const cnetmod::http::request_context&)
            -> std::expected<std::shared_ptr<system::role_service>, error_code>
        {
            auto r = roles_factory.make_repository();
            auto ur = user_roles_factory.make_repository();
            auto rd = role_depts_factory.make_repository();
            if (!r || !ur || !rd)
                return std::unexpected{error_code::upstream_unavailable};
            return std::make_shared<system::role_service>(
                std::move(*r), std::move(*ur), std::move(*rd));
        };
    auto& menus_factory = components.get<application::repository_factory<system::sys_menu>>();
    auto& audit_factory =
        components.get<application::repository_factory<cnetboot::framework::audit_log_record>>();
    bindings.inspection =
        [&menus_factory, &audit_factory](const cnetmod::http::request_context&)
            -> std::expected<std::shared_ptr<system::system_inspection_service>, error_code>
        {
            auto m = menus_factory.make_repository();
            auto a = audit_factory.make_repository();
            if (!m || !a)
                return std::unexpected{error_code::upstream_unavailable};
            return std::make_shared<system::system_inspection_service>(
                std::move(*m), std::move(*a));
        };
    bindings.sessions = sessions;
    bindings.login_history = login_history;
    bindings.settings = {{"application.name", context.configuration.name},
         {"http.port", std::to_string(context.configuration.http.port)},
         {"management.port", std::to_string(context.configuration.management.port)},
         {"security.jwt.expires_in_seconds",
             std::to_string(context.configuration.security.jwt.expires_in_seconds)},
         {"security.jwt.session_idle_seconds",
             std::to_string(context.configuration.security.jwt.session_idle_seconds)},
         {"identity.principal_cache_seconds",
             std::to_string(options->principal_cache_seconds)}};
    bindings.authorization = std::move(authorization);
    bind_identity_routes(context.routes, std::move(bindings));
    return {};
}

void identity_module::declare_offline_contract(const offline_contract_context& context) const
{
    identity_bindings bindings;
    bindings.auth.openapi = context.openapi;
    bindings.auth.edge = std::make_shared<cnetboot::framework::web::edge_options>();
    bind_identity_routes(context.routes, std::move(bindings),
        cnetboot::framework::web::route_mode::contract);
}

} // namespace cnetboot::bootstrap
