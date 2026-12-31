module cnetboot.bootstrap.tenant;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.error;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.storage.s3_object_storage;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.controller.oidc_auth_controller;
import cnetboot.tenant.service.oidc_auth_service;
import cnetboot.tenant.service.webhook_service;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
namespace tenant_mod = cnetboot::tenant;

} // namespace

void tenant_module::register_transports(app::registration_context& context)
{
    auto& di = context.components;
    di.singleton<tenant_mod::webhook_dispatcher>([](app::component_resolver& r) {
        auto http = r.shared<web::outbound_http_client>();
        tenant_mod::webhook_transport transport =
            [http = std::move(http)](const tenant_mod::webhook_delivery& d)
                -> cnetmod::task<bool>
            {
                web::outbound_http_request req{
                    .method = "POST",
                    .url = d.endpoint_url,
                    .headers = {
                        {"Content-Type", "application/json"},
                        {"X-Webhook-Id", d.delivery_id},
                        {"X-Webhook-Event", d.event_type},
                        {"X-Webhook-Timestamp", std::to_string(d.timestamp_sec)},
                        {"X-Webhook-Signature", d.signature},
                    },
                    .body = d.payload,
                    .allow_private_network = false,
                };
                const auto resp = co_await http->send(req);
                co_return resp && resp->status_code >= 200 && resp->status_code < 300;
            };
        return std::make_shared<tenant_mod::webhook_dispatcher>(std::move(transport));
    });

    starters{di}.provide<cnetboot::framework::storage::object_storage>(
        [](app::component_resolver& r)
            -> std::shared_ptr<cnetboot::framework::storage::object_storage>
        {
            namespace cfg = cnetboot::framework::config;
            namespace st = cnetboot::framework::storage;
            const auto storage =
                r.get<app::options_monitor<cfg::storage_options>>(
                    cfg::storage_section_name).current();
            if (storage->backend == "s3")
            {
                logger::info{"cnetboot: object storage backend=s3 endpoint={} bucket={}",
                             storage->s3_endpoint, storage->s3_bucket};
                auto http = r.shared<web::outbound_http_client>();
                st::s3_http_transport transport =
                    [http = std::move(http)](const st::s3_http_request& req)
                        -> cnetmod::task<std::expected<st::s3_http_response, std::string>>
                    {
                        std::string body_str;
                        if (!req.body.empty())
                        {
                            body_str.assign(
                                reinterpret_cast<const char*>(req.body.data()),
                                req.body.size());
                        }
                        const auto resp = co_await http->send(web::outbound_http_request{
                            .method = req.method,
                            .url = req.url,
                            .headers = req.headers,
                            .body = std::move(body_str),
                            .allow_private_network = true,
                        });
                        if (!resp)
                            co_return std::unexpected{resp.error()};
                        std::vector<std::byte> bytes;
                        bytes.reserve(resp->body.size());
                        for (const char ch : resp->body)
                            bytes.push_back(static_cast<std::byte>(ch));
                        co_return st::s3_http_response{
                            .status_code = resp->status_code,
                            .body = std::move(bytes),
                        };
                    };
                return std::make_shared<st::s3_object_storage>(
                    st::s3_storage_config{
                        .endpoint = storage->s3_endpoint,
                        .region = storage->s3_region,
                        .bucket = storage->s3_bucket,
                        .access_key_id = storage->s3_access_key_id,
                        .secret_access_key = storage->s3_secret_access_key,
                        .path_style = storage->s3_path_style,
                    },
                    std::move(transport));
            }
            logger::info{"cnetboot: object storage backend=local root={}",
                         storage->local_root};
            return std::make_shared<st::local_object_storage>(storage->local_root, storage->persistent_volume);
        });
}

namespace {
auto oidc_service(app::composition_context& context) -> std::shared_ptr<tenant_mod::oidc_auth_service>
{
    auto& di = context.components;
    auto workspaces = di.shared<saas::workspace_directory>();
    auto http = di.shared<web::outbound_http_client>();
    namespace cfg = cnetboot::framework::config;
    const auto oidc_cfg =
        di.get<app::options_monitor<cfg::oidc_options>>(cfg::oidc_section_name).current();
    std::map<std::string, tenant_mod::oidc_provider_config, std::less<>> oidc_providers;
    for (const auto& p : oidc_cfg->providers)
    {
        oidc_providers.emplace(p.name, tenant_mod::oidc_provider_config{
            .name = p.name,
            .authorize_url = p.authorize_url,
            .token_url = p.token_url,
            .client_id = p.client_id,
            .redirect_uri = p.redirect_uri,
            .scopes = p.scopes,
        });
    }

    tenant_mod::oidc_code_exchanger oidc_exchanger =
        [http = std::move(http)](const tenant_mod::oidc_provider_config& provider,
            std::string_view code)
            -> cnetmod::task<std::expected<saas::oidc_identity,
                cnetboot::framework::error::error_code>>
        {
            using cnetboot::framework::error::error_code;
            if (provider.token_url.empty() || code.empty())
                co_return std::unexpected{error_code::auth_token_invalid};
            const auto form = std::format(
                "grant_type=authorization_code&code={}&client_id={}&redirect_uri={}",
                code, provider.client_id, provider.redirect_uri);
            const auto resp = co_await http->send(web::outbound_http_request{
                .method = "POST",
                .url = provider.token_url,
                .headers = {
                    {"Content-Type", "application/x-www-form-urlencoded"},
                    {"Accept", "application/json"},
                },
                .body = form,
                .allow_private_network = false,
            });
            if (!resp || resp->status_code < 200 || resp->status_code >= 300)
                co_return std::unexpected{error_code::upstream_unavailable};
            const auto doc = cnetmod::json::parse_document(resp->body);
            if (!doc || !doc->is_object())
                co_return std::unexpected{error_code::auth_token_invalid};
            const auto sub = cnetmod::json::value_or(*doc, "sub", std::string{});
            if (sub.empty())
                co_return std::unexpected{error_code::auth_token_invalid};
            co_return saas::oidc_identity{
                .provider = provider.name,
                .subject = sub,
                .email = cnetmod::json::value_or(*doc, "email", std::string{}),
                .email_verified = cnetmod::json::value_or(*doc, "email_verified", false),
            };
        };

    return std::make_shared<tenant_mod::oidc_auth_service>(
        std::move(oidc_providers), workspaces, std::move(oidc_exchanger));
}
} // namespace

void tenant_module::bind_oidc(module_builder& builder)
{
    tenant_mod::declare_oidc_auth_routes(builder.routes, {
        .service = builder.runtime_dependencies(oidc_service),
        .openapi = builder.openapi,
        .mode = builder.mode(),
    });
}

} // namespace cnetboot::bootstrap
