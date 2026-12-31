export module cnetboot.system.service.auth_service;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.framework.security.current_user;
import cnetboot.system.domain.sys_user;
import cnetboot.system.dto.auth_dto;
import cnetboot.system.service.login_guard;
import cnetboot.system.service.login_history_service;

export namespace cnetboot::system {

struct auth_service_options
{
    std::string default_registration_role{"consumer"};
    std::string guest_email_domain{"@guest.local"};
};

/** Authentication use cases; controllers only adapt HTTP to this service. */
struct auth_dependencies
{
    cnetmod::application::execution_context& executor;
    const cnetmod::application::jwt_configuration& jwt;
    std::function<std::expected<void, std::error_code>(std::string,
        cnetmod::application::supervised_task)> schedule;
};

class auth_service
{
public:
    auth_service(auth_dependencies dependencies,
        std::shared_ptr<cnetmod::application::managed_repository<sys_user>> users,
        std::shared_ptr<cnetboot::security::jwt_session_store> sessions,
        std::shared_ptr<login_guard> guard,
        std::string decoy_password_hash,
        std::shared_ptr<login_history_service> login_history = {},
        auth_service_options options = {}) noexcept;

    [[nodiscard]] auto login(login_request credentials, std::string client,
        std::string user_agent = {})
        -> cnetmod::task<std::expected<token_response,
            cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto register_email(email_registration_request credentials)
        -> cnetmod::task<std::expected<email_registration_response,
            cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto claim_guest(std::int64_t user_id,
        email_registration_request credentials)
        -> cnetmod::task<std::expected<email_registration_response,
            cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto refresh_session(const refresh_request& body, const security::current_user* user,
        const security::jwt_session_id* session, std::string client, std::string user_agent)
        -> cnetmod::task<std::expected<token_response, framework::error::error_code>>;
    [[nodiscard]] auto end_session(const security::jwt_session_id* session)
        -> cnetmod::task<std::expected<logout_response, framework::error::error_code>>;
    [[nodiscard]] auto refresh(std::int64_t user_id, std::string username,
        std::int64_t department_id, std::string session_id)
        -> cnetmod::task<std::expected<token_response,
            cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto refresh_with_token(std::string refresh_token,
        std::string client = {}, std::string user_agent = {})
        -> cnetmod::task<std::expected<token_response,
            cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto logout(std::string session_id)
        -> cnetmod::task<std::expected<void,
            cnetboot::framework::error::error_code>>;

private:
    [[nodiscard]] auto check_email_available(const std::string& email)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;
    [[nodiscard]] auto issue_token(std::int64_t user_id,
        const std::string& session_id)
        -> cnetmod::task<std::expected<token_response,
            cnetboot::framework::error::error_code>>;

    auth_dependencies dependencies_;
    std::shared_ptr<cnetmod::application::managed_repository<sys_user>> users_;
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions_;
    std::shared_ptr<login_guard> guard_;
    std::string decoy_password_hash_;
    std::shared_ptr<login_history_service> login_history_;
    auth_service_options options_;
};

} // namespace cnetboot::system
