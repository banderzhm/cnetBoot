export module cnetboot.system.mapper.redis_login_attempt_mapper;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.system.mapper.login_attempt_mapper;

export namespace cnetboot::system {

class redis_login_attempt_mapper final : public login_attempt_mapper
{
    std::shared_ptr<cnetmod::redis::redis_template> redis_;

public:
    explicit redis_login_attempt_mapper(std::shared_ptr<cnetmod::redis::redis_template> redis);
    auto locked(std::string_view username, std::string_view client)
        -> cnetmod::task<std::expected<bool, std::error_code>> override;
    auto increment(login_subject subject, std::string_view value, failure_rule rule)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
    auto clear_account(std::string_view username)
        -> cnetmod::task<std::expected<void, std::error_code>> override;
};

} // namespace cnetboot::system
