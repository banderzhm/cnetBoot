module cnetboot.system.service.auth_service;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.orm;
import cnetmod.security.jwt;
import cnetmod.security.password;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.security.current_user;
import cnetboot.system.domain.sys_role;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.sys_user_role;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.service.login_guard;
import cnetboot.system.service.login_history_service;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;

} // namespace

auth_service::auth_service(
    auth_dependencies dependencies,
    std::shared_ptr<cnetmod::application::managed_repository<sys_user>> users,
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions,
    std::shared_ptr<login_guard> guard,
    std::string decoy_password_hash,
    std::shared_ptr<login_history_service> login_history,
    auth_service_options options) noexcept
    : dependencies_{std::move(dependencies)},
      users_{std::move(users)},
      sessions_{std::move(sessions)},
      guard_{std::move(guard)},
      decoy_password_hash_{std::move(decoy_password_hash)},
      login_history_{std::move(login_history)},
      options_{std::move(options)}
{}

auto auth_service::login(login_request credentials, std::string client, std::string user_agent)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    const bool email_login = credentials.username.contains('@');
    if (email_login)
        credentials.username = normalize_account_email(credentials.username);
    if (credentials.username.empty() || credentials.username.size() > (email_login ? 128u : 64u) ||
        credentials.password.empty() || credentials.password.size() > 128 ||
        (email_login && !valid_account_email(credentials.username)))
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto guard_key = normalize_account_email(credentials.username);
    if (auto admitted = co_await guard_->admit(guard_key, client); !admitted)
        co_return std::unexpected{admitted.error()};

    cnetmod::orm::query_wrapper<sys_user> query;
    query.eq(&sys_user::user_name, credentials.username).limit(2);
    auto found = co_await users_->list(query);
    if (!found.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    auto candidates = std::move(found.data);
    if (email_login)
    {
        cnetmod::orm::query_wrapper<sys_user> by_email;
        by_email.eq(&sys_user::email, credentials.username).limit(2);
        auto emails = co_await users_->list(by_email);
        if (!emails.ok())
            co_return std::unexpected{error_code::upstream_unavailable};
        for (auto& candidate : emails.data)
        {
            if (std::ranges::none_of(candidates, [&candidate](const auto& existing) {
                    return existing.user_id == candidate.user_id;
                }))
                candidates.push_back(std::move(candidate));
        }
    }

    auto& executor = dependencies_.executor;
    const bool unique_known = candidates.size() == 1 && candidates.front().deleted == 0;
    const auto* user = unique_known ? &candidates.front() : nullptr;
    const bool valid = co_await cnetmod::security::verify_password(
        executor.cpu_pool(),
        executor.event_loop(),
        std::move(credentials.password),
        user ? user->password_hash : decoy_password_hash_);
    if (!user || !valid)
    {
        co_await guard_->record_failure(guard_key, client);
        co_return std::unexpected{error_code::auth_invalid_credentials};
    }
    if (user->status != 0)
        co_return std::unexpected{error_code::auth_account_disabled};
    co_await guard_->record_success(guard_key);

    auto activity = cnetboot::security::jwt_session_activity{
        .ip = client,
        .user_agent = user_agent,
    };
    auto session = co_await sessions_->open(
        cnetboot::security::jwt_session_record{
            .user_id = user->user_id,
            .username = user->user_name,
            .department_id = user->dept_id,
        },
        activity);
    if (!session)
        co_return std::unexpected{session.error()};
    auto token = co_await issue_token(user->user_id, *session);
    if (!token)
        co_return std::unexpected{token.error()};

    if (login_history_)
    {
        const auto task_name = std::format(
            "login-history:{}:{}",
            user->user_id,
            std::hash<std::string_view>{}(*session));
        try
        {
            auto accepted = dependencies_.schedule(
                task_name,
                [history = login_history_,
                    sessions = sessions_,
                    session_id = *session,
                    uid = user->user_id,
                    uname = user->user_name,
                    ip = std::move(client),
                    agent = std::move(user_agent)](cnetmod::cancel_token& cancellation)
                    -> cnetmod::task<std::expected<void, std::error_code>> {
                    if (cancellation.is_cancelled())
                        co_return std::expected<void, std::error_code>{};
                    auto recorded = co_await history->record(uid, uname, ip, agent);
                    if (!recorded)
                    {
                        logger::warn{"failed to persist login history for user {}", uid};
                        co_return std::expected<void, std::error_code>{};
                    }
                    if (cancellation.is_cancelled())
                        co_return std::expected<void, std::error_code>{};
                    auto updated = co_await sessions->touch(
                        session_id,
                        cnetboot::security::jwt_session_activity{
                            .ip = ip,
                            .user_agent = agent,
                            .location = recorded->location_text,
                            .isp = recorded->isp.empty() ? recorded->organization : recorded->isp,
                        });
                    if (!updated)
                        logger::warn{"failed to update login location for user {}", uid};
                    co_return std::expected<void, std::error_code>{};
                });
            if (!accepted)
            {
                logger::warn{
                    "login history task not accepted for user {}: {}",
                    user->user_id,
                    accepted.error().message()
                };
            }
        }
        catch (const std::exception& err)
        {
            logger::warn{"login history task failed for user {}: {}", user->user_id, err.what()};
        }
        catch (...)
        {
            logger::warn{"login history task failed for user {}", user->user_id};
        }
    }
    co_return token;
}

} // namespace cnetboot::system
