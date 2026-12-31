export module cnetboot.system.mapper.login_attempt_mapper;

export import cnetboot.system.domain.login_policy;
import std;
import cnetmod.coro.task;

export namespace cnetboot::system {

class login_attempt_mapper
{
public:
    virtual ~login_attempt_mapper() = default;
    virtual auto locked(std::string_view username, std::string_view client)
        -> cnetmod::task<std::expected<bool, std::error_code>> = 0;
    virtual auto increment(login_subject subject, std::string_view value, failure_rule rule)
        -> cnetmod::task<std::expected<void, std::error_code>> = 0;
    virtual auto clear_account(std::string_view username)
        -> cnetmod::task<std::expected<void, std::error_code>> = 0;
};

} // namespace cnetboot::system
