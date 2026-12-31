module cnetboot.system.service.session_inspection_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.system.domain.sys_login_history;
import cnetboot.system.dto.inspection_dto;
import cnetboot.system.service.login_history_service;

namespace cnetboot::system {

auto session_inspection_service::list() const -> result<std::vector<online_session_item>>
{
    if (!sessions_)
    {
        co_return std::unexpected{error_code::upstream_unavailable};
    }
    auto sessions = co_await sessions_->list();
    if (!sessions)
    {
        co_return std::unexpected{sessions.error()};
    }
    std::vector<online_session_item> items;
    items.reserve(sessions->size());
    for (const auto& s : *sessions)
    {
        items.push_back(
            online_session_item{
                .session_id = s.session_id,
                .user_id = s.user_id,
                .username = s.username,
                .ip = s.ip,
                .user_agent = s.user_agent,
                .location = s.location,
                .isp = s.isp,
                .login_at = s.login_at,
                .last_seen = s.last_seen,
            });
    }
    co_return items;
}

auto session_inspection_service::history(std::int64_t user_id) const
    -> result<std::vector<login_history_item>>
{
    if (!history_)
        co_return std::unexpected{error_code::upstream_unavailable};
    auto history = co_await history_->recent(user_id);
    if (!history)
    {
        co_return std::unexpected{history.error()};
    }
    std::vector<login_history_item> items;
    items.reserve(history->size());
    for (const auto& row : *history)
    {
        items.push_back(
            login_history_item{
                .id = row.id,
                .user_id = row.user_id,
                .username = row.username,
                .ip = row.ip,
                .location_text = row.location_text,
                .isp = row.isp,
                .user_agent = row.user_agent,
                .lookup_status = row.lookup_status,
                .login_at = login_history_time(row),
            });
    }
    co_return items;
}

auto session_inspection_service::revoke(std::int64_t user_id) const -> result<revocation_count>
{
    if (!sessions_)
        co_return std::unexpected{error_code::upstream_unavailable};
    auto revoked = co_await sessions_->revoke_user(user_id);
    if (!revoked)
    {
        co_return std::unexpected{revoked.error()};
    }
    co_return revocation_count{.revoked = static_cast<std::int64_t>(*revoked)};
}

} // namespace cnetboot::system
