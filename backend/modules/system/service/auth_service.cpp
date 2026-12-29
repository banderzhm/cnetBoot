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
import cnetboot.system.domain.sys_role;
import cnetboot.system.domain.sys_user;
import cnetboot.system.domain.sys_user_role;
import cnetboot.system.dto.auth;
import cnetboot.system.service.login_guard;
import cnetboot.system.service.login_history_service;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;

[[nodiscard]] auto valid_registration_password(std::string_view password) -> bool
{
    const auto contains = [password](char first, char last) {
        return std::ranges::any_of(password,
            [first, last](char value) { return value >= first && value <= last; });
    };
    return password.size() >= 12 && password.size() <= 128 &&
        contains('a', 'z') && contains('A', 'Z') && contains('0', '9') &&
        !std::ranges::any_of(password,
            [](unsigned char value) { return value < 32 || value > 126; });
}

} // namespace

auth_service::auth_service(cnetmod::application::application_runtime& runtime,
    std::shared_ptr<cnetmod::application::managed_repository<sys_user>> users,
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions,
    std::shared_ptr<login_guard> guard,
    std::string decoy_password_hash,
    std::shared_ptr<login_history_service> login_history,
    auth_service_options options) noexcept
    : runtime_{&runtime},
      users_{std::move(users)},
      sessions_{std::move(sessions)},
      guard_{std::move(guard)},
      decoy_password_hash_{std::move(decoy_password_hash)},
      login_history_{std::move(login_history)},
      options_{std::move(options)}
{
}

auto auth_service::issue_token(std::int64_t user_id,
    const std::string& session_id)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto& executor = runtime_->executor();
    const auto& jwt = runtime_->configuration().security.jwt;
    const auto lifetime = std::chrono::seconds{jwt.expires_in_seconds};
    auto token = co_await cnetmod::security::sign_jwt(executor.cpu_pool(),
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

auto auth_service::register_email(email_registration_request credentials)
    -> cnetmod::task<std::expected<email_registration_response, error_code>>
{
    credentials.email = normalize_account_email(credentials.email);
    if (!valid_account_email(credentials.email) ||
        !valid_registration_password(credentials.password))
        co_return std::unexpected{error_code::request_invalid_argument};

    cnetmod::orm::query_wrapper<sys_user> legacy_name;
    legacy_name.eq(&sys_user::user_name, credentials.email);
    auto occupied = co_await users_->exists(legacy_name);
    if (!occupied.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!occupied.data.empty() && occupied.data.front())
        co_return std::unexpected{error_code::user_conflict};

    cnetmod::orm::query_wrapper<sys_user> email_query;
    email_query.eq(&sys_user::email, credentials.email);
    auto existing = co_await users_->exists(email_query);
    if (!existing.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!existing.data.empty() && existing.data.front())
        co_return std::unexpected{error_code::user_conflict};

    auto& executor = runtime_->executor();
    auto encoded = co_await cnetmod::security::hash_password(
        executor.cpu_pool(), executor.event_loop(), std::move(credentials.password));
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};

    auto internal_name = "email_" + cnetmod::security::generate_secure_token(24);
    const auto email = std::move(credentials.email);
    const auto role_key = options_.default_registration_role;
    auto created = co_await users_->transaction<void>(
        [email, internal_name = std::move(internal_name), hash = std::move(*encoded), role_key](
            auto& unit) -> cnetmod::task<std::expected<void, std::string>>
        {
            auto roles = unit.template mapper<sys_role>();
            cnetmod::orm::query_wrapper<sys_role> role_query;
            role_query.eq(&sys_role::role_key, role_key).eq(&sys_role::status, 0);
            auto role_res = co_await roles.select_list(role_query);
            if (!role_res.ok() || role_res.data.size() != 1)
                co_return std::unexpected{std::string{"registration role unavailable"}};
            auto users = unit.template mapper<sys_user>();
            sys_user user{
                .user_name = internal_name,
                .password_hash = hash,
                .nick_name = "Email User",
                .email = email,
                .email_verified = 0,
            };
            auto inserted = co_await users.insert(user);
            if (!inserted.ok())
            {
                co_return std::unexpected{std::string{
                    inserted.error_code == 1062 ? "registration conflict" : "registration user insert failed"}};
            }
            if (user.user_id <= 0 || inserted.affected_rows != 1)
                co_return std::unexpected{std::string{"registration user insert failed"}};
            auto links = unit.template mapper<sys_user_role>();
            sys_user_role link{.user_id = user.user_id, .role_id = role_res.data.front().role_id};
            auto assigned = co_await links.insert(link);
            if (!assigned.ok() || assigned.affected_rows != 1)
                co_return std::unexpected{std::string{"registration role binding failed"}};
            co_return {};
        });
    if (!created)
    {
        co_return std::unexpected{created.error() == "registration conflict"
            ? error_code::user_conflict
            : error_code::upstream_unavailable};
    }
    co_return email_registration_response{.email = email, .email_verified = false};
}

auto auth_service::claim_guest(std::int64_t user_id,
    email_registration_request credentials)
    -> cnetmod::task<std::expected<email_registration_response, error_code>>
{
    if (user_id <= 0)
        co_return std::unexpected{error_code::auth_token_missing};
    credentials.email = normalize_account_email(credentials.email);
    if (!valid_account_email(credentials.email) ||
        (!options_.guest_email_domain.empty() &&
            credentials.email.ends_with(options_.guest_email_domain)) ||
        !valid_registration_password(credentials.password))
        co_return std::unexpected{error_code::request_invalid_argument};

    cnetmod::orm::query_wrapper<sys_user> self_query;
    self_query.eq(&sys_user::user_id, user_id).limit(1);
    auto found = co_await users_->list(self_query);
    if (!found.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (found.data.empty())
        co_return std::unexpected{error_code::request_not_found};
    auto user = std::move(found.data.front());
    if (!options_.guest_email_domain.empty() &&
        !user.email.ends_with(options_.guest_email_domain))
        co_return std::unexpected{error_code::auth_forbidden};

    cnetmod::orm::query_wrapper<sys_user> legacy_name;
    legacy_name.eq(&sys_user::user_name, credentials.email);
    auto occupied = co_await users_->exists(legacy_name);
    if (!occupied.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!occupied.data.empty() && occupied.data.front())
        co_return std::unexpected{error_code::user_conflict};

    cnetmod::orm::query_wrapper<sys_user> email_query;
    email_query.eq(&sys_user::email, credentials.email);
    auto existing = co_await users_->exists(email_query);
    if (!existing.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!existing.data.empty() && existing.data.front())
        co_return std::unexpected{error_code::user_conflict};

    auto& executor = runtime_->executor();
    auto encoded = co_await cnetmod::security::hash_password(
        executor.cpu_pool(), executor.event_loop(), std::move(credentials.password));
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};

    user.email = std::move(credentials.email);
    user.password_hash = std::move(*encoded);
    user.email_verified = 0;
    auto updated = co_await users_->update_by_id(user);
    if (!updated.ok())
    {
        co_return std::unexpected{updated.error_code == 1062
            ? error_code::user_conflict
            : error_code::upstream_unavailable};
    }
    co_return email_registration_response{.email = user.email, .email_verified = false};
}

auto auth_service::login(login_request credentials, std::string client,
    std::string user_agent)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    const bool email_login = credentials.username.contains('@');
    if (email_login)
        credentials.username = normalize_account_email(credentials.username);
    if (credentials.username.empty() ||
        credentials.username.size() > (email_login ? 128u : 64u) ||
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

    auto& executor = runtime_->executor();
    const bool unique_known = candidates.size() == 1 && candidates.front().deleted == 0;
    const auto* user = unique_known ? &candidates.front() : nullptr;
    const bool valid = co_await cnetmod::security::verify_password(
        executor.cpu_pool(), executor.event_loop(), std::move(credentials.password),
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
        const auto task_name = std::format("login-history:{}:{}",
            user->user_id, std::hash<std::string_view>{}(*session));
        cnetmod::application::recovery_policy one_shot;
        one_shot.budget = std::chrono::milliseconds::zero();
        try
        {
            auto accepted = runtime_->spawn_managed(
                task_name,
                [history = login_history_, sessions = sessions_, session_id = *session,
                 uid = user->user_id, uname = user->user_name,
                 ip = std::move(client), agent = std::move(user_agent)](
                    cnetmod::cancel_token& cancellation)
                    -> cnetmod::task<std::expected<void, std::error_code>>
                {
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
                    auto updated = co_await sessions->touch(session_id,
                        cnetboot::security::jwt_session_activity{
                            .ip = ip,
                            .user_agent = agent,
                            .location = recorded->location_text,
                            .isp = recorded->isp.empty()
                                ? recorded->organization
                                : recorded->isp,
                        });
                    if (!updated)
                        logger::warn{"failed to update login location for user {}", uid};
                    co_return std::expected<void, std::error_code>{};
                },
                one_shot, false);
            if (!accepted)
            {
                logger::warn{"login history task not accepted for user {}: {}",
                    user->user_id, accepted.error().message()};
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

auto auth_service::refresh(std::int64_t user_id, std::string username,
    std::int64_t department_id, std::string session_id)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto rotated = co_await sessions_->rotate(session_id,
        cnetboot::security::jwt_session_record{
            .user_id = user_id,
            .username = std::move(username),
            .department_id = department_id,
        });
    if (!rotated)
        co_return std::unexpected{rotated.error()};
    co_return co_await issue_token(user_id, *rotated);
}

auto auth_service::refresh_with_token(std::string refresh_token,
    std::string client, std::string user_agent)
    -> cnetmod::task<std::expected<token_response, error_code>>
{
    auto record = co_await sessions_->touch(refresh_token);
    if (!record)
        co_return std::unexpected{record.error()};
    if (!record->has_value())
        co_return std::unexpected{error_code::auth_token_invalid};
    auto rotated = co_await sessions_->rotate(refresh_token, **record,
        cnetboot::security::jwt_session_activity{
            .ip = std::move(client),
            .user_agent = std::move(user_agent),
        });
    if (!rotated)
        co_return std::unexpected{rotated.error()};
    co_return co_await issue_token((*record)->user_id, *rotated);
}

auto auth_service::logout(std::string session_id)
    -> cnetmod::task<std::expected<void, error_code>>
{
    auto revoked = co_await sessions_->revoke(session_id);
    if (!revoked)
        co_return std::unexpected{revoked.error()};
    co_return std::expected<void, error_code>{};
}

} // namespace cnetboot::system
