module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.system.service.login_guard;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.system.mapper.login_attempt_mapper;
import cnetboot.framework.error;

export namespace cnetboot::system {

struct login_protection_options
{
    std::uint32_t max_account_failures{5};
    std::uint32_t max_client_failures{20};
    std::int64_t window_seconds{900};
    std::int64_t lock_seconds{900};
};

[[nodiscard]] auto validate_login_protection(const login_protection_options& options)
    -> std::expected<void, std::string>;

class login_guard
{
public:
    login_guard(std::shared_ptr<login_attempt_mapper> store,
        login_protection_options options);

    [[nodiscard]] auto admit(std::string_view username, std::string_view client)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto record_failure(std::string_view username, std::string_view client)
        -> cnetmod::task<void>;

    [[nodiscard]] auto record_success(std::string_view username) -> cnetmod::task<void>;

private:
    [[nodiscard]] auto count(login_subject subject, std::string_view value, std::uint32_t limit)
        -> cnetmod::task<void>;

    std::shared_ptr<login_attempt_mapper> store_;
    login_protection_options options_;
};

} // namespace cnetboot::system

CNETMOD_JSON(cnetboot::system::login_protection_options,
    CNETMOD_JSON_FIELD(max_account_failures),
    CNETMOD_JSON_FIELD(max_client_failures),
    CNETMOD_JSON_FIELD(window_seconds),
    CNETMOD_JSON_FIELD(lock_seconds))
