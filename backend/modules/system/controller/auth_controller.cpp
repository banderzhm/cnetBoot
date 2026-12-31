module cnetboot.system.controller.auth_controller;

import std;
import cnetboot.framework.security.authorization;
import cnetboot.system.service.permission_service;
import cnetboot.framework.web.schema_reflect;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.current_user;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.route_handler;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.service.auth_service;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

constexpr std::size_t max_login_body{4096};

[[nodiscard]] auto handle_login(const auth_route_dependencies& dependencies,
    cnetmod::http::request_context& request,
    const login_request& credentials)
    -> cnetmod::task<web::typed_api_result<token_response>>
{
    if (!dependencies.service || !dependencies.edge)
        co_return std::unexpected{error_code::upstream_unavailable};

    co_return co_await dependencies.service->login(
        credentials, web::client_ip(request, *dependencies.edge),
        std::string{request.get_header("User-Agent")});
}

[[nodiscard]] auto handle_claim_guest(const auth_route_dependencies& dependencies,
    cnetmod::http::request_context& request,
    const email_registration_request& credentials)
    -> cnetmod::task<web::typed_api_result<email_registration_response>>
{
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    const auto* user = request.scope().find<cnetboot::security::current_user>();
    if (!user)
        co_return std::unexpected{error_code::auth_token_missing};
    co_return co_await dependencies.service->claim_guest(user->id, credentials);
}

[[nodiscard]] auto handle_refresh(const auth_route_dependencies& dependencies,
    cnetmod::http::request_context& request,
    const refresh_request& body)
    -> cnetmod::task<web::typed_api_result<token_response>>
{
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return co_await dependencies.service->refresh_session(body,
        request.scope().find<security::current_user>(),
        request.scope().find<security::jwt_session_id>(),
        dependencies.edge ? web::client_ip(request, *dependencies.edge) : std::string{},
        std::string{request.get_header("User-Agent")});
}

[[nodiscard]] auto handle_logout(const auth_route_dependencies& dependencies,
    cnetmod::http::request_context& request)
    -> cnetmod::task<web::typed_api_result<logout_response>>
{
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return co_await dependencies.service->end_session(request.scope().find<security::jwt_session_id>());
}

} // namespace

void declare_auth_routes(cnetmod::http::router& routes,
    auth_route_dependencies dependencies, web::route_mode mode)
{
    if (!web::route_enabled(mode, dependencies.service, dependencies.edge, dependencies.permissions))
        throw std::invalid_argument{"auth routes require login, permission and edge services"};
    auto deps = std::make_shared<auth_route_dependencies>(std::move(dependencies));
    web::api_router api{routes, deps->openapi};

    auto auth = web::service_api<auth_service>::bind(api, mode, deps->service);
    auto permissions = web::service_api<permission_service>::bind(api, mode, deps->permissions);
    web::service_api operations{api, deps};

    auth.post<&auth_service::register_email>(
        {.path = "/api/auth/register",
         .summary = "Register a new account by email and password",
         .operation_id = "authRegister",
         .tag = "auth", .max_body_bytes = max_login_body,
         .is_anonymous = true,
         .metadata = web::with_rate_limit(web::anonymous(), web::rate_limit_policy::login)});

    operations.post<&handle_login>(
        {.path = "/api/auth/login",
         .summary = "Authenticate user and issue JWT token pair",
         .operation_id = "authLogin",
         .tag = "auth", .max_body_bytes = max_login_body,
         .is_anonymous = true,
         .metadata = web::with_rate_limit(web::anonymous(), web::rate_limit_policy::login),
         .repeat_submit_seconds = 3});

    operations.post<&handle_claim_guest>(
        {.path = "/api/auth/claim-guest",
         .summary = "Bind an email and password to an authenticated guest account",
         .operation_id = "authClaimGuest",
         .tag = "auth", .max_body_bytes = max_login_body});

    operations.post<&handle_refresh>(
        {.path = "/api/auth/refresh",
         .summary = "Refresh active JWT session",
         .operation_id = "authRefresh",
         .tag = "auth", .max_body_bytes = max_login_body,
         .is_anonymous = true,
         .metadata = web::optional_identity(),
         .optional_body_schema = web::json_schema_for<refresh_request>()});

    operations.post<&handle_logout>(
        {.path = "/api/auth/logout",
         .summary = "Revoke active JWT session",
         .operation_id = "authLogout",
         .tag = "auth", .max_body_bytes = max_login_body});

    permissions.get<&permission_service::authorization>(
        {.path = "/api/system/users/:id/authorization",
         .summary = "Query roles and permissions for a user",
         .operation_id = "getUserAuthorization",
         .tag = "system",
         .decorate = [](cnetmod::http::handler_fn next) {
             return security::require_self_or_permission("id", "system:user:query", std::move(next));
         }});
}

} // namespace cnetboot::system
