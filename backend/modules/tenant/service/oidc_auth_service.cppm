export module cnetboot.tenant.service.oidc_auth_service;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.tenant.dto.oidc_dto;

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

using oidc_code_exchanger = std::function<cnetmod::task<
    std::expected<cnetboot::framework::saas::oidc_identity, cnetboot::framework::error::error_code>>(
    const oidc_provider_config& provider,
    std::string_view code)>;

class oidc_state_store
{
public:
    [[nodiscard]] auto issue(std::string_view provider) -> cnetmod::task<std::string>;
    [[nodiscard]] auto consume(std::string_view provider, std::string_view state) -> cnetmod::task<bool>;

private:
    mutable cnetmod::async_shared_mutex state_guard_;
    std::map<std::string, std::string, std::less<>> pending_;
    std::atomic<std::uint64_t> sequence_{0};
};

class oidc_auth_service
{
    using error_code = framework::error::error_code;
    std::map<std::string, oidc_provider_config, std::less<>> providers_;
    std::shared_ptr<framework::saas::workspace_directory> workspaces_;
    oidc_code_exchanger exchange_code_;
    oidc_state_store states_;

public:
    oidc_auth_service(
        std::map<std::string, oidc_provider_config, std::less<>> providers,
        std::shared_ptr<framework::saas::workspace_directory> workspaces,
        oidc_code_exchanger exchange_code)
        : providers_{std::move(providers)},
          workspaces_{std::move(workspaces)},
          exchange_code_{std::move(exchange_code)}
    {}

    auto authorize(std::string_view provider_name)
        -> cnetmod::task<std::expected<dto::oidc_authorize_response, error_code>>;
    auto callback(std::string_view provider_name, const dto::oidc_callback_request& body)
        -> cnetmod::task<std::expected<dto::oidc_callback_response, error_code>>;
};

} // namespace cnetboot::tenant
