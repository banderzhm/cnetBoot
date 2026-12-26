module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.error;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.async_job;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.records;
import cnetboot.framework.saas.redis_gas_bank;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.tenant_lifecycle;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.storage.s3_object_storage;
import cnetboot.framework.tenant;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.tenant.controller.api_key_auth_middleware;
import cnetboot.tenant.controller.oidc_auth_routes;
import cnetboot.tenant.controller.tenant_control_routes;
import cnetboot.tenant.domain.records;
import cnetboot.tenant.mapper;
import cnetboot.tenant.service.api_key_webhook;
import cnetboot.tenant.service.webhook_resource_store;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;
namespace tenant_ctx = cnetboot::framework::tenant;
namespace tenant_mod = cnetboot::tenant;

} // namespace

auto tenant_module::name() const -> std::string_view { return "tenant"; }

void tenant_module::configure_options(app::options_registry& options)
{
    namespace cfg = cnetboot::framework::config;
    options.section<cfg::storage_options>(std::string{cfg::storage_section_name})
        .validate(cfg::validate_storage_options);
    options.section<cfg::oidc_options>(std::string{cfg::oidc_section_name})
        .validate(cfg::validate_oidc_options);
}

auto tenant_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;

    app::add_repository<saas::tenant_capsule_record>(di, primary_source());
    app::add_repository<saas::gas_ledger_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_api_key_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_webhook_record>(di, primary_source());
    app::add_repository<tenant_mod::saas_workspace_invite_record>(di, primary_source());

    di.singleton<tenant_mod::tenant_mapper>([](app::component_resolver& r) {
        return std::make_shared<tenant_mod::tenant_mapper>(
            owned_repository<tenant_mod::saas_api_key_record>(r),
            owned_repository<tenant_mod::saas_webhook_record>(r),
            owned_repository<tenant_mod::saas_workspace_invite_record>(r));
    });

    di.singleton<saas::tenant_capsule_store>([](app::component_resolver&) {
        return std::make_shared<saas::tenant_capsule_store>();
    });

    di.singleton<saas::mysql_tenant_capsule_sync>([](app::component_resolver& r) {
        return std::make_shared<saas::mysql_tenant_capsule_sync>(
            owned_repository<saas::tenant_capsule_record>(r),
            r.get<saas::tenant_capsule_store>());
    });

    di.singleton<saas::mysql_gas_ledger_writer>([](app::component_resolver& r) {
        return std::make_shared<saas::mysql_gas_ledger_writer>(
            owned_repository<saas::gas_ledger_record>(r));
    });

    di.singleton<saas::redis_gas_bank>([](app::component_resolver& r) {
        auto& redis = r.get<cnetmod::redis::redis_template>(std::string{session_cache});
        return std::make_shared<saas::redis_gas_bank>(redis);
    });

    di.singleton<saas::gas_bank>([](app::component_resolver& r) -> std::shared_ptr<saas::gas_bank> {
        return r.shared<saas::redis_gas_bank>();
    });

    di.singleton<saas::event_spine>([](app::component_resolver& r) {
        namespace outbox = cnetboot::framework::outbox;
        auto spine = std::make_shared<saas::event_spine>();
        auto store = r.shared<outbox::outbox_store>();
        spine->add_reactor({
            .name = "outbox-durable-sink",
            .topic_pattern = "*",
            .handler = [store](const saas::tenant_event& ev) -> cnetmod::task<bool> {
                const auto saved = co_await store->append(outbox::outbox_event{
                    .tenant_id = ev.tenant_id,
                    .aggregate_type = ev.aggregate_type,
                    .aggregate_id = ev.aggregate_id,
                    .event_type = ev.event_type,
                    .payload_json = ev.payload_json,
                    .next_attempt_at_ms = ev.occurred_at_ms,
                });
                co_return saved.has_value();
            },
        });
        return spine;
    });

    di.singleton<saas::hierarchy_directory>([](app::component_resolver&) {
        return std::make_shared<saas::hierarchy_directory>();
    });

    di.singleton<saas::drain_tracker>([](app::component_resolver&) {
        return std::make_shared<saas::drain_tracker>();
    });

    di.singleton<tenant_mod::api_key_store>([](app::component_resolver&) {
        return std::make_shared<tenant_mod::api_key_store>();
    });

    di.singleton<saas::workspace_directory>([](app::component_resolver&) {
        return std::make_shared<saas::workspace_directory>();
    });

    di.singleton<tenant_mod::webhook_resource_store>([](app::component_resolver& r) {
        return std::make_shared<tenant_mod::webhook_resource_store>(
            r.shared<tenant_mod::tenant_mapper>());
    });

    const auto jwt_secret = context.configuration.security.jwt.secret;
    di.singleton<cnetboot::security::secret_vault>([jwt_secret](app::component_resolver&) {
        auto vault = std::make_shared<cnetboot::security::secret_vault>();
        const auto* env_key = std::getenv("CNETBOOT_VAULT_KEY");
        const std::string_view material =
            (env_key != nullptr && *env_key != '\0')
                ? std::string_view{env_key}
                : (!jwt_secret.empty() ? std::string_view{jwt_secret}
                                       : std::string_view{"cnetboot-dev-vault-key"});
        (void)vault->add_passphrase_key("v1", material, true);
        return vault;
    });

    di.singleton<saas::tenant_lifecycle_coordinator>([](app::component_resolver&) {
        return std::make_shared<saas::tenant_lifecycle_coordinator>();
    });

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

    di.singleton<cnetboot::framework::storage::object_storage>(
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
            return std::make_shared<st::local_object_storage>(storage->local_root);
        });

    return {};
}

auto tenant_module::compose(app::composition_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    const auto tenant_opts =
        di.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();

    auto capsules = di.shared<saas::tenant_capsule_store>();
    capsules->put({
        .tenant_id = tenant_opts->default_tenant,
        .plan = "enterprise",
        .allow_thinking = true,
        .allow_fast_mode = true,
    });

    capsule_sync_ = di.shared<saas::mysql_tenant_capsule_sync>();
    (void)di.shared<saas::mysql_gas_ledger_writer>();
    (void)di.shared<saas::redis_gas_bank>();

    if (auto wiring = di.shared<durable_wiring_state>())
    {
        wiring->durable_saas_store.store(true, std::memory_order_release);
        wiring->durable_gas_bank.store(true, std::memory_order_release);
        wiring->durable_object_storage.store(true, std::memory_order_release);
    }

    auto openapi = di.shared<web::openapi_builder>();
    auto drain = di.shared<saas::drain_tracker>();
    auto api_keys = di.shared<tenant_mod::api_key_store>();
    auto workspaces = di.shared<saas::workspace_directory>();
    auto webhooks = di.shared<tenant_mod::webhook_dispatcher>();
    auto webhook_store = di.shared<tenant_mod::webhook_resource_store>();
    auto tenant_mapper = di.shared<tenant_mod::tenant_mapper>();
    auto vault = di.shared<cnetboot::security::secret_vault>();
    auto lifecycle = di.shared<saas::tenant_lifecycle_coordinator>();
    auto storage = di.shared<cnetboot::framework::storage::object_storage>();
    auto http = di.shared<web::outbound_http_client>();

    capsules_ = capsules;
    drain_ = drain;
    tenant_mapper_ = tenant_mapper;
    api_keys_ = api_keys;
    webhooks_ = webhooks;
    webhook_store_ = webhook_store;
    workspaces_ = workspaces;
    vault_ = vault;
    mq_ = di.shared<cnetboot::framework::mq::message_queue>();
    mq_options_ = *di.get<app::options_monitor<cnetboot::framework::config::mq_options>>(
        cnetboot::framework::config::mq_section_name).current();

    // Wire outbox relay wildcard handler:
    // - mq.backend == "outbox": dispatch directly to signed tenant webhooks.
    // - mq.backend != "outbox" (e.g. redis_stream): publish to MQ for consumer-group fan-out.
    if (auto relay = di.shared<cnetboot::framework::outbox::outbox_relay>())
    {
        const bool publish_to_mq = (mq_ != nullptr && mq_options_.backend != "outbox");
        relay->register_handler(
            "*",
            [webhooks, capsules, mq = mq_, publish_to_mq](
                const cnetboot::framework::outbox::outbox_event& ev)
                -> cnetmod::task<std::expected<void, std::string>>
            {
                if (publish_to_mq)
                {
                    const auto pub = co_await mq->publish({
                        .topic = "events",
                        .tenant_id = ev.tenant_id,
                        .event_type = ev.event_type,
                        .payload_json = ev.payload_json,
                    });
                    if (!pub)
                        co_return std::unexpected{pub.error()};
                    co_return {};
                }
                const auto scope = saas::tenant_scope_issuer::issue_from_store(
                    *capsules, ev.tenant_id);
                if (!scope)
                    co_return {};
                (void)co_await webhooks->dispatch(*scope, ev.event_type, ev.payload_json);
                co_return {};
            });
    }

    // Wire graceful drain state into /health/ready so load balancers stop routing on SIGTERM.
    if (auto readiness = di.shared<cnetboot::framework::health::readiness_aggregator>())
    {
        readiness->add_check(
            "drain", true,
            [drain]() -> cnetmod::task<cnetboot::framework::health::probe_check_result>
            {
                if (drain->draining())
                {
                    co_return cnetboot::framework::health::probe_check_result{
                        .name = "drain",
                        .healthy = false,
                        .detail = "server is draining in-flight requests",
                    };
                }
                co_return cnetboot::framework::health::probe_check_result{
                    .name = "drain",
                    .healthy = true,
                    .detail = "accepting traffic",
                };
            });
    }

    tenant_mod::declare_tenant_control_routes(context.routes, {
        .capsules = capsules,
        .api_keys = api_keys,
        .webhooks = webhooks,
        .webhook_store = webhook_store,
        .vault = vault,
        .lifecycle = std::move(lifecycle),
        .storage = std::move(storage),
        .workspaces = workspaces,
        .jobs = std::make_shared<saas::async_job_runner>(drain.get()),
        .mapper = tenant_mapper,
        .openapi = openapi,
    });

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

    tenant_mod::declare_oidc_auth_routes(context.routes, {
        .providers = std::move(oidc_providers),
        .workspaces = workspaces,
        .exchange_code = std::move(oidc_exchanger),
        .openapi = openapi,
    });

    context.middleware.push_back(
        tenant_mod::api_key_auth_middleware(std::move(api_keys)));
    return {};
}

auto tenant_module::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    if (capsule_sync_)
    {
        const auto synced = co_await capsule_sync_->sync_once();
        if (synced)
        {
            logger::info{"cnetboot: synchronized {} tenant capsule(s) from MySQL", *synced};
        }
        else
        {
            logger::warn{"cnetboot: initial tenant capsule sync skipped: {}", synced.error()};
        }

        auto sync = capsule_sync_;
        auto& exec = runtime.executor();
        (void)runtime.spawn_managed(
            "cnetboot-tenant-capsule-sync",
            [sync, &exec](cnetmod::cancel_token& token)
                -> cnetmod::task<std::expected<void, std::error_code>>
            {
                while (!token.is_cancelled())
                {
                    if (!co_await exec.sleep(std::chrono::seconds{60}, token))
                        break;
                    if (const auto count = co_await sync->sync_once(); !count)
                    {
                        logger::warn{
                            "cnetboot: tenant capsule refresh failed (retaining snapshot): {}",
                            count.error()};
                    }
                }
                co_return std::expected<void, std::error_code>{};
            });
    }

    // Hydrate tenant control-plane state (API keys, webhooks, invites) from MySQL on cold start.
    if (tenant_mapper_)
    {
        if (api_keys_)
        {
            if (const auto keys = co_await tenant_mapper_->list_api_keys())
            {
                for (const auto& row : *keys)
                {
                    tenant_mod::api_key_record rec{
                        .key_id = row.key_id,
                        .tenant_id = row.tenant_id,
                        .name = row.name,
                        .prefix = row.prefix,
                        .key_hash = row.key_hash,
                        .created_at_ms = row.created_at_ms,
                        .expires_at_ms = row.expires_at_ms,
                        .revoked = row.revoked != 0,
                    };
                    if (const auto parsed = cnetmod::json::parse<std::vector<std::string>>(
                            row.scopes_json))
                    {
                        for (const auto& s : *parsed)
                            rec.scopes.insert(s);
                    }
                    if (rec.scopes.empty())
                        rec.scopes.insert("*");
                    api_keys_->hydrate(std::move(rec));
                }
                logger::info{"cnetboot: hydrated {} tenant API key(s) from MySQL", keys->size()};
            }
            else
            {
                logger::warn{"cnetboot: tenant API key hydration skipped: {}", keys.error()};
            }
        }

        if (webhook_store_ || webhooks_)
        {
            if (const auto hooks = co_await tenant_mapper_->list_webhooks())
            {
                for (const auto& row : *hooks)
                {
                    if (webhook_store_)
                        webhook_store_->hydrate(row);
                    if (webhooks_)
                    {
                        std::string secret = row.encrypted_secret;
                        if (vault_ && capsules_)
                        {
                            if (const auto scope = saas::tenant_scope_issuer::issue_from_store(
                                    *capsules_, row.tenant_id))
                            {
                                if (const auto unsealed = vault_->unseal(*scope, row.encrypted_secret))
                                    secret = *unsealed;
                            }
                        }
                        tenant_mod::webhook_subscription sub{
                            .subscription_id = row.subscription_id,
                            .tenant_id = row.tenant_id,
                            .endpoint_url = row.endpoint_url,
                            .signing_secret = std::move(secret),
                            .enabled = row.enabled != 0,
                        };
                        if (const auto parsed = cnetmod::json::parse<std::vector<std::string>>(
                                row.events_json))
                        {
                            for (const auto& ev : *parsed)
                                sub.events.insert(ev);
                        }
                        if (sub.events.empty())
                            sub.events.insert("*");
                        webhooks_->hydrate(std::move(sub));
                    }
                }
                logger::info{"cnetboot: hydrated {} tenant webhook(s) from MySQL", hooks->size()};
            }
            else
            {
                logger::warn{"cnetboot: tenant webhook hydration skipped: {}", hooks.error()};
            }
        }

        if (workspaces_)
        {
            if (const auto invites = co_await tenant_mapper_->list_invites())
            {
                for (const auto& row : *invites)
                {
                    workspaces_->hydrate_invite(saas::workspace_invite{
                        .token = row.token,
                        .tenant_id = row.tenant_id,
                        .email = row.email,
                        .role = row.role,
                        .dept_id = row.dept_id,
                        .expires_at_ms = row.expires_at_ms,
                        .accepted = row.accepted != 0,
                    });
                }
                logger::info{"cnetboot: hydrated {} workspace invite(s) from MySQL", invites->size()};
            }
            else
            {
                logger::warn{"cnetboot: workspace invite hydration skipped: {}", invites.error()};
            }
        }
    }

    // Start distributed MQ consumer worker when mq.backend != "outbox".
    if (mq_ && mq_options_.backend != "outbox" && webhooks_ && capsules_)
    {
        auto mq = mq_;
        auto webhooks = webhooks_;
        auto capsules = capsules_;
        const auto batch_size = static_cast<std::size_t>(mq_options_.batch_size);
        auto& exec = runtime.executor();
        (void)runtime.spawn_managed(
            "cnetboot-mq-consumer",
            [mq, webhooks, capsules, batch_size, &exec](cnetmod::cancel_token& token)
                -> cnetmod::task<std::expected<void, std::error_code>>
            {
                while (!token.is_cancelled())
                {
                    const auto consumed = co_await mq->consume_batch(
                        "events", batch_size,
                        [webhooks, capsules](const cnetboot::framework::mq::mq_message& msg)
                            -> cnetmod::task<std::expected<void, std::string>>
                        {
                            const auto scope = saas::tenant_scope_issuer::issue_from_store(
                                *capsules, msg.tenant_id);
                            if (!scope)
                                co_return {};
                            (void)co_await webhooks->dispatch(
                                *scope, msg.event_type, msg.payload_json);
                            co_return {};
                        });
                    if (!consumed)
                        logger::warn{"cnetboot: mq-consumer error: {}", consumed.error()};
                    if (!co_await exec.sleep(std::chrono::milliseconds{500}, token))
                        break;
                }
                co_return std::expected<void, std::error_code>{};
            });
    }
    co_return std::expected<void, std::error_code>{};
}

auto tenant_module::on_stopping(app::application_runtime&)
    -> cnetmod::task<void>
{
    if (drain_)
    {
        drain_->begin_drain();
        const bool drained = drain_->wait_drained(std::chrono::seconds{10});
        logger::info{"cnetboot: graceful drain completed={}", drained};
    }
    co_return;
}

} // namespace cnetboot::bootstrap
