module cnetboot.tenant.controller.api_key_auth_middleware;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.security.current_user;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.tenant.service.api_key_service;

namespace cnetboot::tenant {
namespace {

[[nodiscard]] auto extract_api_key(const cnetmod::http::request_context& req) -> std::string_view
{
    if (const auto header = req.get_header("X-API-Key"); !header.empty())
        return header;
    if (const auto auth = req.get_header("Authorization"); auth.starts_with("ApiKey "))
        return auth.substr(7);
    return {};
}

} // namespace

auto api_key_auth_middleware(std::shared_ptr<api_key_service> keys) -> cnetmod::http::middleware_fn
{
    return [keys = std::move(keys)](
               cnetmod::http::request_context& req,
               cnetmod::http::next_fn next) -> cnetmod::task<void> {
        const auto raw = extract_api_key(req);
        if (raw.empty() || !keys)
        {
            co_await next();
            co_return;
        }

        auto authed = co_await keys->authenticate(raw);
        if (!authed)
        {
            cnetboot::framework::web::respond_error(req, authed.error());
            co_return;
        }

        req.scope().bind(std::make_shared<cnetboot::security::current_user>(std::move(authed->principal)));
        req.scope().bind(
            std::make_shared<cnetboot::framework::tenant::tenant_context>(
                cnetboot::framework::tenant::tenant_context{
                    .tenant_id = std::move(authed->tenant_id),
                    .from_header = true,
                }));
        co_await next();
    };
}

} // namespace cnetboot::tenant
