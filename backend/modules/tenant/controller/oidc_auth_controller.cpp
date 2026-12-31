module cnetboot.tenant.controller.oidc_auth_controller;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.tenant.service.oidc_auth_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.dto.oidc_dto;

namespace cnetboot::tenant {
namespace {

namespace web = cnetboot::framework::web;

auto authorize(oidc_auth_service& service, std::string_view provider)
    -> cnetmod::task<web::typed_api_result<dto::oidc_authorize_response>>
{
    co_return service.authorize(provider);
}

} // namespace

void declare_oidc_auth_routes(cnetmod::http::router& routes, oidc_auth_context context)
{
    auto api = web::service_api<oidc_auth_service>::bind({routes, context.openapi}, context.mode, context.service);

    api.get<&authorize>(
        {.path = "/api/v1/auth/oidc/:provider/authorize",
         .summary = "Generate enterprise OIDC/SSO authorization redirect URL",
         .operation_id = "oidcAuthorize",
         .tag = "auth",
         .is_anonymous = true});

    api.post<&oidc_auth_service::callback>(
        {.path = "/api/v1/auth/oidc/:provider/callback",
         .summary = "Complete enterprise OIDC/SSO login and resolve user workspaces",
         .operation_id = "oidcCallback",
         .tag = "auth",
         .is_anonymous = true});
}

} // namespace cnetboot::tenant
