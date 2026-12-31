module cnetboot.system.service.auth_service;

import std;
import cnetmod.coro.task;
import cnetmod.application;
import cnetmod.security.jwt;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.security.current_user;
import cnetboot.system.dto.auth_dto;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;

} // namespace

auto auth_service::issue_token(std::int64_t user_id, const std::string& session_id)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto& executor = dependencies_.executor;
    const auto& jwt = dependencies_.jwt;
    const auto lifetime = std::chrono::seconds{jwt.expires_in_seconds};
    auto token = co_await cnetmod::security::sign_jwt(
        executor.cpu_pool(),
        executor.event_loop(),
        cnetmod::security::jwt_sign_options{
            .issuer = jwt.issuer,
            .subject = std::to_string(user_id),
            .lifetime = lifetime,
            .custom_claims = {{"sid", session_id}},
        },
        jwt.secret);
    if (!token)
    {
        (void)co_await sessions_->revoke(session_id);
        co_return std::unexpected{error_code::system_internal_error};
    }
    co_return token_response{
        .access_token = std::move(*token),
        .refresh_token = session_id,
        .expires_in = lifetime.count(),
    };
}

auto auth_service::refresh_session(
    const refresh_request& body,
    const security::current_user* user,
    const security::jwt_session_id* session,
    std::string client,
    std::string user_agent) -> cnetmod::task<std::expected<token_response, framework::error::error_code>>
{
    if (!body.refresh_token.empty())
        co_return co_await refresh_with_token(body.refresh_token, std::move(client), std::move(user_agent));
    if (!user || !session)
        co_return std::unexpected{error_code::auth_token_missing};
    co_return co_await refresh(user->id, user->username, user->department_id, session->value);
}

auto auth_service::end_session(const security::jwt_session_id* session)
    -> cnetmod::task<std::expected<logout_response, framework::error::error_code>>
{
    if (!session)
        co_return std::unexpected{error_code::auth_token_missing};
    if (auto result = co_await logout(session->value); !result)
        co_return std::unexpected{result.error()};
    co_return logout_response{.revoked = true};
}

auto auth_service::refresh(
    std::int64_t user_id,
    std::string username,
    std::int64_t department_id,
    std::string session_id) -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto rotated = co_await sessions_->rotate(
        session_id,
        cnetboot::security::jwt_session_record{
            .user_id = user_id,
            .username = std::move(username),
            .department_id = department_id,
        });
    if (!rotated)
        co_return std::unexpected{rotated.error()};
    co_return co_await issue_token(user_id, *rotated);
}

auto auth_service::refresh_with_token(std::string refresh_token, std::string client, std::string user_agent)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto record = co_await sessions_->touch(refresh_token);
    if (!record)
        co_return std::unexpected{record.error()};
    if (!record->has_value())
        co_return std::unexpected{error_code::auth_token_invalid};
    auto rotated = co_await sessions_->rotate(
        refresh_token,
        **record,
        cnetboot::security::jwt_session_activity{
            .ip = std::move(client),
            .user_agent = std::move(user_agent),
        });
    if (!rotated)
        co_return std::unexpected{rotated.error()};
    co_return co_await issue_token((*record)->user_id, *rotated);
}

auto auth_service::logout(std::string session_id) -> cnetmod::task<std::expected<void, error_code>>
{
    auto revoked = co_await sessions_->revoke(session_id);
    if (!revoked)
        co_return std::unexpected{revoked.error()};
    co_return std::expected<void, error_code>{};
}

} // namespace cnetboot::system
