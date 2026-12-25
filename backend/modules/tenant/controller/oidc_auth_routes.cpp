module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.oidc_auth_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.validation;

namespace cnetboot::tenant {
namespace {

using error_code = cnetboot::framework::error::error_code;
namespace web = cnetboot::framework::web;

struct oidc_callback_body
{
    std::optional<std::string> code;
    std::optional<std::string> state;
};

} // namespace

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

void declare_oidc_auth_routes(cnetmod::http::router& routes, oidc_auth_context context)
{
    auto shared_ctx = std::make_shared<oidc_auth_context>(std::move(context));
    if (!shared_ctx->states)
        shared_ctx->states = std::make_shared<oidc_state_store>();

    web::api_router api{routes, shared_ctx->openapi};

    api.get_json(
        {.path = "/api/v1/auth/oidc/:provider/authorize",
         .summary = "Generate enterprise OIDC/SSO authorization redirect URL",
         .operation_id = "oidcAuthorize",
         .tag = "auth",
         .is_anonymous = true},
        [ctx = shared_ctx](cnetmod::http::request_context& req)
            -> cnetmod::task<web::api_result>
        {
            const auto provider_name = req.param("provider");
            const auto it = ctx->providers.find(std::string{provider_name});
            if (it == ctx->providers.end())
                co_return std::unexpected{error_code::request_not_found};
            const auto& cfg = it->second;
            const auto state = ctx->states->issue(provider_name);
            const auto url = std::format(
                "{}?response_type=code&client_id={}&redirect_uri={}&scope={}&state={}",
                cfg.authorize_url, cfg.client_id, cfg.redirect_uri, cfg.scopes, state);
            co_return cnetmod::json::object({
                {"provider", cfg.name},
                {"state", state},
                {"authorizeUrl", url},
            });
        });

    api.post_json<oidc_callback_body>(
        {.path = "/api/v1/auth/oidc/:provider/callback",
         .summary = "Complete enterprise OIDC/SSO login and resolve user workspaces",
         .operation_id = "oidcCallback",
         .tag = "auth",
         .is_anonymous = true},
        [ctx = shared_ctx](cnetmod::http::request_context& req,
            const oidc_callback_body& body) -> cnetmod::task<web::api_result>
        {
            const auto provider_name = req.param("provider");
            const auto it = ctx->providers.find(std::string{provider_name});
            if (it == ctx->providers.end())
                co_return std::unexpected{error_code::request_not_found};

            web::validator v;
            v.required("code", body.code.value_or(""))
                .required("state", body.state.value_or(""));
            if (!v.finish())
                co_return std::unexpected{error_code::request_invalid_argument};
            if (!ctx->states->consume(provider_name, *body.state))
                co_return std::unexpected{error_code::auth_token_invalid};
            if (!ctx->exchange_code || !ctx->workspaces)
                co_return std::unexpected{error_code::upstream_unavailable};

            const auto identity = co_await ctx->exchange_code(it->second, *body.code);
            if (!identity)
                co_return std::unexpected{identity.error()};

            const auto user_id = ctx->workspaces->find_user_by_oidc(
                identity->provider, identity->subject);
            if (!user_id)
                co_return std::unexpected{error_code::user_not_found};

            auto workspaces_json = cnetmod::json::array();
            for (const auto& ws : ctx->workspaces->list_user_workspaces(*user_id))
            {
                workspaces_json.get_array().push_back(cnetmod::json::object({
                    {"tenantId", ws.tenant_id},
                    {"role", ws.role},
                    {"deptId", ws.dept_id},
                }));
            }
            co_return cnetmod::json::object({
                {"userId", *user_id},
                {"provider", identity->provider},
                {"email", identity->email},
                {"workspaces", std::move(workspaces_json)},
            });
        });
}

} // namespace cnetboot::tenant
