module cnetboot.tenant.service.oidc_auth_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.tenant.dto.oidc_dto;

namespace cnetboot::tenant {

auto oidc_state_store::issue(std::string_view provider) -> std::string
{
    const auto seq = sequence_.fetch_add(1, std::memory_order_relaxed) + 1;
    auto state = std::format("oidc_{}_{}", provider, seq);
    std::scoped_lock lock{mutex_};
    pending_[state] = std::string{provider};
    return state;
}

auto oidc_state_store::consume(std::string_view provider, std::string_view state) -> bool
{
    std::scoped_lock lock{mutex_};
    const auto it = pending_.find(state);
    if (it == pending_.end() || it->second != provider)
        return false;
    pending_.erase(it);
    return true;
}

auto oidc_auth_service::authorize(std::string_view provider_name)
    -> std::expected<dto::oidc_authorize_response, error_code>
{
    const auto it = providers_.find(provider_name);
    if (it == providers_.end())
        return std::unexpected{error_code::request_not_found};
    const auto& cfg = it->second;
    const auto state = states_.issue(provider_name);
    const auto url = std::format(
        "{}?response_type=code&client_id={}&redirect_uri={}&scope={}&state={}",
        cfg.authorize_url, cfg.client_id, cfg.redirect_uri, cfg.scopes, state);
    return dto::oidc_authorize_response{
        .provider = cfg.name,
        .state = state,
        .authorizeUrl = url,
    };
}

auto oidc_auth_service::callback(std::string_view provider_name, const dto::oidc_callback_request& body)
    -> cnetmod::task<std::expected<dto::oidc_callback_response, error_code>>
{
    const auto it = providers_.find(provider_name);
    if (it == providers_.end())
        co_return std::unexpected{error_code::request_not_found};

    if (!states_.consume(provider_name, *body.state))
        co_return std::unexpected{error_code::auth_token_invalid};
    if (!exchange_code_ || !workspaces_)
        co_return std::unexpected{error_code::upstream_unavailable};

    const auto identity = co_await exchange_code_(it->second, *body.code);
    if (!identity)
        co_return std::unexpected{identity.error()};

    const auto user_id = workspaces_->find_user_by_oidc(
        identity->provider, identity->subject);
    if (!user_id)
        co_return std::unexpected{error_code::user_not_found};

    dto::oidc_callback_response resp{
        .userId = *user_id,
        .provider = identity->provider,
        .email = identity->email,
    };
    for (const auto& ws : workspaces_->list_user_workspaces(*user_id))
    {
        resp.workspaces.push_back({
            .tenantId = ws.tenant_id,
            .role = ws.role,
            .deptId = ws.dept_id,
        });
    }
    co_return resp;
}

} // namespace cnetboot::tenant
