export module cnetboot.system.service.session_inspection_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.system.dto.inspection_dto;
import cnetboot.system.service.login_history_service;

export namespace cnetboot::system {

class session_inspection_service
{
    using error_code = framework::error::error_code;
    template <class T>
    using result = cnetmod::task<std::expected<T, error_code>>;
    std::shared_ptr<security::jwt_session_store> sessions_;
    std::shared_ptr<login_history_service> history_;

public:
    session_inspection_service(
        std::shared_ptr<security::jwt_session_store> sessions,
        std::shared_ptr<login_history_service> history)
        : sessions_{std::move(sessions)},
          history_{std::move(history)}
    {}

    auto list() const -> result<std::vector<online_session_item>>;
    auto history(std::int64_t user_id) const -> result<std::vector<login_history_item>>;
    auto revoke(std::int64_t user_id) const -> result<revocation_count>;
};

} // namespace cnetboot::system
