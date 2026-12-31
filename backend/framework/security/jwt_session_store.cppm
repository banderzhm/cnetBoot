module;

#include <cnetmod/json.hpp>

export module cnetboot.framework.security.jwt_session_store;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.error;

export namespace cnetboot::security {

struct jwt_session_record
{
    std::int64_t user_id{};
    std::string username;
    std::int64_t department_id{};
};

struct jwt_session_activity
{
    static auto bounded_user_agent(std::string_view value) -> std::string
    {
        return std::string{value.substr(0, 512)};
    }

    std::string ip;
    std::string user_agent;
    std::string location;
    std::string isp;
};

struct jwt_online_session
{
    std::string session_id;
    std::int64_t user_id{};
    std::string username;
    std::string ip;
    std::string user_agent;
    std::string location;
    std::string isp;
    std::string login_at;
    std::string last_seen;
};

struct jwt_session_id
{
    std::string value;
};
[[nodiscard]] auto jwt_session_key(std::string_view session_id)
    -> std::string;


class jwt_session_store
{
public:
    static constexpr std::size_t session_id_bytes{16};
    jwt_session_store(std::shared_ptr<cnetmod::redis::redis_template> redis,
        std::chrono::seconds idle_timeout);


    [[nodiscard]] auto open(const jwt_session_record& record,
        const jwt_session_activity& activity = {})
        -> cnetmod::task<std::expected<std::string, cnetboot::framework::error::error_code>>;


    [[nodiscard]] auto touch(std::string_view session_id,
        const jwt_session_activity& activity = {})
        -> cnetmod::task<std::expected<std::optional<jwt_session_record>,
            cnetboot::framework::error::error_code>>;


    [[nodiscard]] auto rotate(std::string_view session_id, const jwt_session_record& record,
        const jwt_session_activity& activity = {})
        -> cnetmod::task<std::expected<std::string, cnetboot::framework::error::error_code>>;


    [[nodiscard]] auto revoke(std::string_view session_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto list()
        -> cnetmod::task<std::expected<std::vector<jwt_online_session>,
            cnetboot::framework::error::error_code>>;

    [[nodiscard]] auto revoke_user(std::int64_t user_id)
        -> cnetmod::task<std::expected<std::size_t,
            cnetboot::framework::error::error_code>>;

private:
    std::shared_ptr<cnetmod::redis::redis_template> redis_;
    std::chrono::seconds idle_timeout_;
};
} // namespace cnetboot::security

CNETMOD_JSON(cnetboot::security::jwt_session_record,
    CNETMOD_JSON_FIELD(user_id),
    CNETMOD_JSON_FIELD(username),
    CNETMOD_JSON_FIELD(department_id))
