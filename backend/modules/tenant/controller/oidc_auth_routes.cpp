
module;

#include <cnetmod/json_codec.hpp>

module cnetboot.tenant.controller.oidc_auth_routes;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.response;
import cnetboot.framework.web.route_handler;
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
    if (context.openapi)
    {
        context.openapi
            ->add_operation({
                .method = "GET",
                .path = "/api/v1/auth/oidc/{provider}/authorize",
                .summary = "Generate enterprise OIDC/SSO authorization redirect URL",
                .operation_id = "oidcAuthorize",
                .tags = {"auth"},
                .requires_auth = false,
            })
            .add_operation({
                .method = "POST",
                .path = "/api/v1/auth/oidc/{provider}/callback",
                .summary = "Complete enterprise OIDC/SSO login and resolve user workspaces",
                .operation_id = "oidcCallback",
                .tags = {"auth"},
                .requires_auth = false,
            });
    }

    auto shared_ctx = std::make_shared<oidc_auth_context>(std::move(context));
    if (!shared_ctx->states)
        shared_ctx->states = std::make_shared<oidc_state_store>();

    routes.get(
        "/api/v1/auth/oidc/:provider/authorize",
        [ctx = shared_ctx](cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto provider_name = req.param("provider");
            const auto it = ctx->providers.find(std::string{provider_name});
            if (it == ctx->providers.end())
            {
                web::respond_error(req, error_code::request_not_found);
                co_return;
            }
            const auto& cfg = it->second;
            const auto state = ctx->states->issue(provider_name);
            const auto url = std::format(
                "{}?response_type=code&client_id={}&redirect_uri={}&scope={}&state={}",
                cfg.authorize_url, cfg.client_id, cfg.redirect_uri, cfg.scopes, state);
            web::respond_document(req, cnetmod::json::object({
                {"provider", cfg.name},
                {"state", state},
                {"authorizeUrl", url},
            }));
            co_return;
        },
        web::anonymous());

    routes.post(
        "/api/v1/auth/oidc/:provider/callback",
        [ctx = shared_ctx](cnetmod::http::request_context& req) -> cnetmod::task<void>
        {
            const auto provider_name = req.param("provider");
            const auto it = ctx->providers.find(std::string{provider_name});
            if (it == ctx->providers.end())
            {
                web::respond_error(req, error_code::request_not_found);
                co_return;
            }
            const auto body = cnetmod::json::parse_lenient<oidc_callback_body>(
                co_await req.read_full_body());
            if (!body)
            {
                web::respond_error(req, error_code::request_invalid_argument);
                co_return;
            }
            web::validator v;
            v.required("code", body->code.value_or(""))
                .required("state", body->state.value_or(""));
            if (!v.finish())
            {
                web::respond_error(req, error_code::request_invalid_argument);
                co_return;
            }
            if (!ctx->states->consume(provider_name, *body->state))
            {
                web::respond_error(req, error_code::auth_token_invalid);
                co_return;
            }
            if (!ctx->exchange_code || !ctx->workspaces)
            {
                web::respond_error(req, error_code::upstream_unavailable);
                co_return;
            }

            const auto identity = co_await ctx->exchange_code(it->second, *body->code);
            if (!identity)
            {
                web::respond_error(req, identity.error());
                co_return;
            }

            const auto user_id = ctx->workspaces->find_user_by_oidc(
                identity->provider, identity->subject);
            if (!user_id)
            {
                web::respond_error(req, error_code::user_not_found);
                co_return;
            }

            auto workspaces_json = cnetmod::json::array();
            for (const auto& ws : ctx->workspaces->list_user_workspaces(*user_id))
            {
                workspaces_json.get_array().push_back(cnetmod::json::object({
                    {"tenantId", ws.tenant_id},
                    {"role", ws.role},
                    {"deptId", ws.dept_id},
                }));
            }
            web::respond_document(req, cnetmod::json::object({
                {"userId", *user_id},
                {"provider", identity->provider},
                {"email", identity->email},
                {"workspaces", std::move(workspaces_json)},
            }));
            co_return;
        },
        web::anonymous());
}

} // namespace cnetboot::tenant
