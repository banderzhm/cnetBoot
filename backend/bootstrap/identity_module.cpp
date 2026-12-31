module cnetboot.bootstrap.identity;

import std;
import cnetboot.system.service.session_inspection_service;
import cnetboot.system.dto.inspection_dto;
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
import cnetboot.system.mapper.menu_mapper;
import cnetboot.system.mapper.department_access_mapper;
import cnetboot.system.domain.permission_queries;
import cnetboot.system.mapper.user_mapper;
import cnetboot.system.domain.user_repository;
import cnetboot.system.mapper.system_mapper_registry;
import cnetboot.system.mapper.role_mapper;
import cnetboot.system.service.permission_service;
import cnetboot.system.service.auth_service;
import cnetboot.system.service.login_guard;
import cnetboot.system.mapper.redis_login_attempt_store;
import cnetboot.system.domain.login_attempt_store;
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

    struct decoy_password
    {
        std::string encoded;
    };

    class principal_loader_fn
    {
    public:
        principal_loader_fn(
            std::shared_ptr<application::managed_repository<system::sys_user>> users,
            std::shared_ptr<system::permission_service> authorization) noexcept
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
            std::shared_ptr<system::permission_service> authorization,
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
        std::shared_ptr<system::permission_service> authorization_;
    };

    /** Resolves one data-permission-bound user service for a request. */
    struct user_service_resolver_fn
    {
        application::repository_factory<system::sys_user>& users;
        std::shared_ptr<system::system_mapper_registry> registry;

        [[nodiscard]] auto operator()(
            const cnetmod::http::request_context& request) const
            -> std::expected<std::unique_ptr<system::user_service>, error_code>
        {
            auto rows = users.for_request(request);
            if (!rows)
                return std::unexpected{error_code::upstream_unavailable};
            return std::make_unique<system::user_service>(
                std::make_unique<system::user_mapper>(std::move(*rows), registry));
        }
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
        system::inspection_route_context inspection;
    };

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
    context.components.singleton<system::permission_service>(
        [](application::component_resolver& resolver)
        {
            return std::make_shared<system::permission_service>(
                resolver.shared<system::role_mapper>(),
                resolver.shared<system::menu_mapper>(),
                std::make_shared<system::department_access_mapper>(
                    owned_repository<system::sys_role_dept>(resolver),
                    owned_repository<system::sys_dept>(resolver),
                    resolver.shared<system::system_mapper_registry>()));
        });

    context.components.singleton<security::jwt_session_store>(
        [idle = std::chrono::seconds{jwt.session_idle_seconds}](
            application::component_resolver& resolver)
        {
            return std::make_shared<security::jwt_session_store>(
                resolver.shared<cnetmod::redis::redis_template>(session_cache), idle);
        });
    context.components.singleton<system::login_attempt_store>(
        [](application::component_resolver& resolver) -> std::shared_ptr<system::login_attempt_store>
        {
            return std::make_shared<system::redis_login_attempt_store>(
                resolver.shared<cnetmod::redis::redis_template>(session_cache));
        });
    context.components.singleton<system::login_guard>(
        [login = options->login](application::component_resolver& resolver)
        {
            return std::make_shared<system::login_guard>(
                resolver.shared<system::login_attempt_store>(), login);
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

namespace {
auto make_users_resolver(const application::component_container& components)
{
    return user_service_resolver_fn{
        components.get<application::repository_factory<system::sys_user>>(),
        components.shared<system::system_mapper_registry>()};
}

auto make_roles_resolver(const application::component_container& components)
{
    auto& roles_factory = components.get<application::repository_factory<system::sys_role>>();
    auto& user_roles_factory = components.get<application::repository_factory<system::sys_user_role>>();
    auto& role_depts_factory = components.get<application::repository_factory<system::sys_role_dept>>();
    return [&roles_factory, &user_roles_factory, &role_depts_factory](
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
}

auto make_inspection_resolver(const application::component_container& components)
{
    auto& menus_factory = components.get<application::repository_factory<system::sys_menu>>();
    auto& audit_factory =
        components.get<application::repository_factory<cnetboot::framework::audit_log_record>>();
    return [&menus_factory, &audit_factory](const cnetmod::http::request_context&)
        -> std::expected<std::shared_ptr<system::system_inspection_service>, error_code>
    {
        auto m = menus_factory.make_repository();
        auto a = audit_factory.make_repository();
        if (!m || !a)
            return std::unexpected{error_code::upstream_unavailable};
        return std::make_shared<system::system_inspection_service>(
            std::move(*m), std::move(*a));
    };
}

auto identity_dependencies(application::composition_context& context) -> identity_bindings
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
    auto authorization = components.shared<system::permission_service>();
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
    bindings.auth = {.service = std::move(authentication), .edge = edge};
    bindings.inspection.sessions = system::session_inspection_service{sessions, login_history};
    bindings.inspection.settings = {{"application.name", context.configuration.name},
         {"http.port", std::to_string(context.configuration.http.port)},
         {"management.port", std::to_string(context.configuration.management.port)},
         {"security.jwt.expires_in_seconds",
             std::to_string(context.configuration.security.jwt.expires_in_seconds)},
         {"security.jwt.session_idle_seconds",
             std::to_string(context.configuration.security.jwt.session_idle_seconds)},
         {"identity.principal_cache_seconds",
             std::to_string(options->principal_cache_seconds)}};
    bindings.auth.permissions = std::move(authorization);
    return bindings;
}
} // namespace

void identity_module::bind(module_builder& builder) const
{
    auto deps = builder.runtime_dependencies(identity_dependencies);
    deps.auth.openapi = builder.openapi;
    auto users = builder.request_factory(make_users_resolver);
    auto roles = builder.request_factory(make_roles_resolver);
    auto inspection = builder.request_factory(make_inspection_resolver);
    system::declare_auth_routes(builder.routes, std::move(deps.auth), builder.mode());
    system::declare_user_routes(builder.routes, std::move(users), builder.openapi);
    system::declare_role_routes(builder.routes, std::move(roles), builder.openapi);
    system::declare_inspection_queries(builder.routes, std::move(inspection), builder.openapi);
    system::declare_session_routes(builder.routes, std::move(deps.inspection), builder.openapi);
}

} // namespace cnetboot::bootstrap
