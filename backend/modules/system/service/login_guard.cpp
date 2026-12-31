module cnetboot.system.service.login_guard;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetboot.system.mapper.login_attempt_mapper;
import cnetboot.framework.error;

namespace cnetboot::system {
namespace {

using error_code = cnetboot::framework::error::error_code;

} // namespace

auto validate_login_protection(const login_protection_options& options) -> std::expected<void, std::string>
{
    if (options.max_account_failures == 0 || options.max_client_failures == 0)
        return std::unexpected{std::string{"login failure threshold must be >= 1"}};
    if (options.window_seconds <= 0 || options.lock_seconds <= 0)
        return std::unexpected{std::string{"login window_seconds and lock_seconds must be > 0"}};
    return {};
}

login_guard::login_guard(std::shared_ptr<login_attempt_mapper> store, login_protection_options options)
    : store_{std::move(store)},
      options_{options}
{
    if (!store_)
        throw std::invalid_argument{"login guard requires an attempt store"};
    if (auto valid = validate_login_protection(options_); !valid)
        throw std::invalid_argument{valid.error()};
}

auto login_guard::admit(std::string_view username, std::string_view client)
    -> cnetmod::task<std::expected<void, error_code>>
{
    auto held = co_await store_->locked(username, client);
    if (!held)
    {
        logger::warn{"login guard unavailable: {}", held.error().message()};
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    if (*held)
        co_return std::unexpected{error_code::auth_account_locked};
    co_return std::expected<void, error_code>{};
}

auto login_guard::record_failure(std::string_view username, std::string_view client) -> cnetmod::task<void>
{
    co_await count(login_subject::account, username, options_.max_account_failures);
    co_await count(login_subject::client, client, options_.max_client_failures);
}

auto login_guard::record_success(std::string_view username) -> cnetmod::task<void>
{
    if (auto cleared = co_await store_->clear_account(username); !cleared)
        logger::warn{"login guard could not clear failures: {}", cleared.error().message()};
}

auto login_guard::count(login_subject subject, std::string_view value, std::uint32_t limit)
    -> cnetmod::task<void>
{
    const failure_rule rule{
        limit,
        std::chrono::seconds{options_.window_seconds},
        std::chrono::seconds{options_.lock_seconds}
    };
    if (auto saved = co_await store_->increment(subject, value, rule); !saved)
        logger::warn{"login guard could not record a failure: {}", saved.error().message()};
}

} // namespace cnetboot::system
