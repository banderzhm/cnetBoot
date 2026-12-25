
export module cnetboot.tenant.controller.oidc_auth_routes;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.web.openapi;

export namespace cnetboot::tenant {


struct oidc_provider_config
{
    std::string name;          ///< e.g. "github", "google", "feishu", "dingtalk", "okta"
    std::string authorize_url; ///< e.g. "https://accounts.google.com/o/oauth2/v2/auth"
    std::string token_url;
    std::string client_id;
    std::string redirect_uri;
    std::string scopes{"openid email profile"};
};


using oidc_code_exchanger = std::function<cnetmod::task<std::expected<
    cnetboot::framework::saas::oidc_identity, cnetboot::framework::error::error_code>>(
    const oidc_provider_config& provider, std::string_view code)>;


class oidc_state_store
{
public:
    [[nodiscard]] auto issue(std::string_view provider) -> std::string;
    [[nodiscard]] auto consume(std::string_view provider, std::string_view state) -> bool;

private:
    mutable std::mutex mutex_;
    std::map<std::string, std::string, std::less<>> pending_;
    std::atomic<std::uint64_t> sequence_{0};
};


struct oidc_auth_context
{
    std::map<std::string, oidc_provider_config, std::less<>> providers;
    std::shared_ptr<oidc_state_store> states;
    std::shared_ptr<cnetboot::framework::saas::workspace_directory> workspaces;
    oidc_code_exchanger exchange_code;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
};


void declare_oidc_auth_routes(cnetmod::http::router& routes, oidc_auth_context context);

} // namespace cnetboot::tenant
