module;

#include <cnetmod/json_codec.hpp>

module cnetboot.system.controller.auth_controller;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.current_user;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.route_handler;
import cnetboot.system.dto.auth;
import cnetboot.system.service.auth_service;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

constexpr std::size_t max_login_body{4096};

[[nodiscard]] auto handle_login(cnetmod::http::request_context& request,
    const login_request& credentials, const auth_route_dependencies& dependencies)
    -> cnetmod::task<web::typed_api_result<token_response>>
{
    if (request.body().size() > max_login_body)
        co_return std::unexpected{error_code::request_invalid_argument};
    if (!dependencies.service || !dependencies.edge)
        co_return std::unexpected{error_code::upstream_unavailable};

    auto result = co_await dependencies.service->login(
        credentials, web::client_ip(request, *dependencies.edge),
        std::string{request.get_header("User-Agent")});
    if (!result)
        co_return std::unexpected{result.error()};
    co_return std::move(*result);
}

[[nodiscard]] auto handle_register(cnetmod::http::request_context& request,
    const email_registration_request& credentials, const auth_route_dependencies& dependencies)
    -> cnetmod::task<web::typed_api_result<email_registration_response>>
{
    if (request.body().size() > max_login_body)
        co_return std::unexpected{error_code::request_invalid_argument};
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    auto result = co_await dependencies.service->register_email(credentials);
    if (!result)
        co_return std::unexpected{result.error()};
    co_return std::move(*result);
}

[[nodiscard]] auto handle_claim_guest(cnetmod::http::request_context& request,
    const email_registration_request& credentials, const auth_route_dependencies& dependencies)
    -> cnetmod::task<web::typed_api_result<email_registration_response>>
{
    if (request.body().size() > max_login_body)
        co_return std::unexpected{error_code::request_invalid_argument};
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    const auto* user = request.scope().find<cnetboot::security::current_user>();
    if (!user)
        co_return std::unexpected{error_code::auth_token_missing};
    auto result = co_await dependencies.service->claim_guest(user->id, credentials);
    if (!result)
        co_return std::unexpected{result.error()};
    co_return std::move(*result);
}

[[nodiscard]] auto handle_refresh(cnetmod::http::request_context& request,
    const auth_route_dependencies& dependencies)
    -> cnetmod::task<web::typed_api_result<token_response>>
{
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!request.body().empty())
    {
        if (auto body = cnetmod::json::parse<refresh_request>(request.body());
            body && !body->refresh_token.empty())
        {
            const auto ip = dependencies.edge
                ? web::client_ip(request, *dependencies.edge)
                : std::string{};
            auto result = co_await dependencies.service->refresh_with_token(
                std::move(body->refresh_token), ip,
                std::string{request.get_header("User-Agent")});
            if (!result)
                co_return std::unexpected{result.error()};
            co_return std::move(*result);
        }
    }
    const auto* user = request.scope().find<cnetboot::security::current_user>();
    const auto* session = request.scope().find<cnetboot::security::jwt_session_id>();
    if (!user || !session)
        co_return std::unexpected{error_code::auth_token_missing};

    auto result = co_await dependencies.service->refresh(
        user->id, user->username, user->department_id, session->value);
    if (!result)
        co_return std::unexpected{result.error()};
    co_return std::move(*result);
}

[[nodiscard]] auto handle_logout(cnetmod::http::request_context& request,
    const auth_route_dependencies& dependencies)
    -> cnetmod::task<web::typed_api_result<logout_response>>
{
    if (!dependencies.service)
        co_return std::unexpected{error_code::upstream_unavailable};
    const auto* session = request.scope().find<cnetboot::security::jwt_session_id>();
    if (!session)
        co_return std::unexpected{error_code::auth_token_missing};

    if (auto result = co_await dependencies.service->logout(session->value); !result)
        co_return std::unexpected{result.error()};
    co_return logout_response{.revoked = true};
}

} // namespace

namespace detail {

void declare_auth_handlers(cnetmod::http::router& routes,
    auth_route_dependencies dependencies)
{
    auto deps = std::make_shared<auth_route_dependencies>(std::move(dependencies));
    web::api_router api{routes, deps->openapi};

    api.post_json<email_registration_request>(
        {.path = "/api/auth/register",
         .summary = "Register a new account by email and password",
         .operation_id = "authRegister",
         .tag = "auth",
         .is_anonymous = true,
         .metadata = web::with_rate_limit(web::anonymous(), web::rate_limit_policy::login)},
        [deps](cnetmod::http::request_context& req, const email_registration_request& body) {
            return handle_register(req, body, *deps);
        });

    api.post_json<login_request>(
        {.path = "/api/auth/login",
         .summary = "Authenticate user and issue JWT token pair",
         .operation_id = "authLogin",
         .tag = "auth",
         .is_anonymous = true,
         .metadata = web::with_rate_limit(web::anonymous(), web::rate_limit_policy::login),
         .repeat_submit_seconds = 3},
        [deps](cnetmod::http::request_context& req, const login_request& body) {
            return handle_login(req, body, *deps);
        });

    api.post_json<email_registration_request>(
        {.path = "/api/auth/claim-guest",
         .summary = "Bind an email and password to an authenticated guest account",
         .operation_id = "authClaimGuest",
         .tag = "auth"},
        [deps](cnetmod::http::request_context& req, const email_registration_request& body) {
            return handle_claim_guest(req, body, *deps);
        });

    api.post_json(
        {.path = "/api/auth/refresh",
         .summary = "Refresh active JWT session",
         .operation_id = "authRefresh",
         .tag = "auth",
         .is_anonymous = true,
         .metadata = web::optional_identity()},
        [deps](cnetmod::http::request_context& req) { return handle_refresh(req, *deps); });

    api.post_json(
        {.path = "/api/auth/logout",
         .summary = "Revoke active JWT session",
         .operation_id = "authLogout",
         .tag = "auth"},
        [deps](cnetmod::http::request_context& req) { return handle_logout(req, *deps); });
}

} // namespace detail

void declare_auth_routes(cnetmod::http::router& routes,
    auth_route_dependencies dependencies)
{
    if (!dependencies.service || !dependencies.edge)
        throw std::invalid_argument{"auth routes require service and edge options"};
    detail::declare_auth_handlers(routes, std::move(dependencies));
}

} // namespace cnetboot::system
