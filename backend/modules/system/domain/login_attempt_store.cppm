export module cnetboot.system.domain.login_attempt_store;

import std;
import cnetmod.coro.task;

export namespace cnetboot::system {

enum class login_subject { account, client };

struct failure_rule
{
    std::uint32_t limit;
    std::chrono::seconds window;
    std::chrono::seconds lock_duration;
};

class login_attempt_store
{
public:
    virtual ~login_attempt_store() = default;
    virtual auto locked(std::string_view username, std::string_view client)
        -> cnetmod::task<std::expected<bool, std::error_code>> = 0;
    virtual auto increment(login_subject subject, std::string_view value, failure_rule rule)
        -> cnetmod::task<std::expected<void, std::error_code>> = 0;
    virtual auto clear_account(std::string_view username)
        -> cnetmod::task<std::expected<void, std::error_code>> = 0;
};

} // namespace cnetboot::system
