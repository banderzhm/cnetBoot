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

[[nodiscard]] auto valid_registration_password(std::string_view password) -> bool
{
    const auto contains = [password](char first, char last) {
        return std::ranges::any_of(password, [first, last](char value) {
            return value >= first && value <= last;
        });
    };
    return password.size() >= 12 && password.size() <= 128 && contains('a', 'z') && contains('A', 'Z') &&
        contains('0', '9') &&
        !std::ranges::any_of(password, [](unsigned char value) { return value < 32 || value > 126; });
}

} // namespace

auto auth_service::check_email_available(const std::string& email)
    -> cnetmod::task<std::expected<void, error_code>>
{
    cnetmod::orm::query_wrapper<sys_user> legacy_name;
    legacy_name.eq(&sys_user::user_name, email);
    auto occupied = co_await users_->exists(legacy_name);
    if (!occupied.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!occupied.data.empty() && occupied.data.front())
        co_return std::unexpected{error_code::user_conflict};

    cnetmod::orm::query_wrapper<sys_user> email_query;
    email_query.eq(&sys_user::email, email);
    auto existing = co_await users_->exists(email_query);
    if (!existing.ok())
        co_return std::unexpected{error_code::upstream_unavailable};
    if (!existing.data.empty() && existing.data.front())
        co_return std::unexpected{error_code::user_conflict};
    co_return std::expected<void, error_code>{};
}

auto auth_service::register_email(email_registration_request credentials)
    -> cnetmod::task<std::expected<email_registration_response, error_code>>
{
    credentials.email = normalize_account_email(credentials.email);
    if (!valid_account_email(credentials.email) || !valid_registration_password(credentials.password))
        co_return std::unexpected{error_code::request_invalid_argument};

    if (auto available = co_await check_email_available(credentials.email); !available)
        co_return std::unexpected{available.error()};

    auto& executor = dependencies_.executor;
    auto encoded = co_await cnetmod::security::hash_password(
        executor.cpu_pool(),
        executor.event_loop(),
        std::move(credentials.password));
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};

    auto internal_name = "email_" + cnetmod::security::generate_secure_token(24);
    const auto email = std::move(credentials.email);
    const auto role_key = options_.default_registration_role;
    auto created = co_await users_->transaction<void>(
        [email, internal_name = std::move(internal_name), hash = std::move(*encoded), role_key](
            auto& unit) -> cnetmod::task<std::expected<void, std::string>> {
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
                    inserted.error_code == 1062 ? "registration conflict"
                                                : "registration user insert failed"
                }};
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
        co_return std::unexpected{
            created.error() == "registration conflict" ? error_code::user_conflict
                                                       : error_code::upstream_unavailable
        };
    }
    co_return email_registration_response{.email = email, .email_verified = false};
}

auto auth_service::claim_guest(std::int64_t user_id, email_registration_request credentials)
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
    if (!options_.guest_email_domain.empty() && !user.email.ends_with(options_.guest_email_domain))
        co_return std::unexpected{error_code::auth_forbidden};

    if (auto available = co_await check_email_available(credentials.email); !available)
        co_return std::unexpected{available.error()};

    auto& executor = dependencies_.executor;
    auto encoded = co_await cnetmod::security::hash_password(
        executor.cpu_pool(),
        executor.event_loop(),
        std::move(credentials.password));
    if (!encoded)
        co_return std::unexpected{error_code::system_internal_error};

    user.email = std::move(credentials.email);
    user.password_hash = std::move(*encoded);
    user.email_verified = 0;
    auto updated = co_await users_->update_by_id(user);
    if (!updated.ok())
    {
        co_return std::unexpected{
            updated.error_code == 1062 ? error_code::user_conflict : error_code::upstream_unavailable
        };
    }
    co_return email_registration_response{.email = user.email, .email_verified = false};
}

} // namespace cnetboot::system
