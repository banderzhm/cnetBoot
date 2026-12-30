module cnetboot.bootstrap.billing;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetboot.billing.controller.billing_routes;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.mapper;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.payment_rails;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.outbox;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.outbound_http_client;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace billing_mod = cnetboot::billing;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

void register_default_plans(billing_mod::billing_engine& engine)
{
    engine.register_plan({
        .plan_id = "free",
        .name = "Free",
        .interval_days = 30,
        .price = {.minor = 0, .currency = "CNY"},
        .included_gas = 5'000,
        .capsule_template = {.plan = "free", .allow_thinking = false, .allow_fast_mode = false, .max_concurrent_streams = 1},
    });
    engine.register_plan({
        .plan_id = "pro",
        .name = "Pro",
        .interval_days = 30,
        .price = {.minor = 9900, .currency = "CNY"},
        .included_gas = 100'000,
        .capsule_template = {.plan = "pro", .allow_thinking = true, .allow_fast_mode = true, .max_concurrent_streams = 4},
    });
    engine.register_plan({
        .plan_id = "enterprise",
        .name = "Enterprise",
        .interval_days = 30,
        .price = {.minor = 49900, .currency = "CNY"},
        .included_gas = 1'000'000,
        .capsule_template = {.plan = "enterprise", .allow_thinking = true, .allow_fast_mode = true, .max_concurrent_streams = 16},
    });
}

} // namespace

auto billing_module::name() const -> std::string_view { return "billing"; }

void billing_module::configure_options(app::options_registry& options)
{
    namespace cfg = cnetboot::framework::config;
    options.section<cfg::billing_options>(std::string{cfg::billing_section_name})
        .validate(cfg::validate_billing_options);
}

auto billing_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;

    app::add_repository<billing_mod::billing_invoice_record>(di, primary_source());
    app::add_repository<billing_mod::billing_subscription_record>(di, primary_source());
    app::add_repository<billing_mod::billing_refund_record>(di, primary_source());
    app::add_repository<billing_mod::billing_journal_record>(di, primary_source());
    app::add_repository<billing_mod::billing_payment_fact_record>(di, primary_source());

    di.singleton<billing_mod::billing_mapper>([](app::component_resolver& r) {
        return std::make_shared<billing_mod::billing_mapper>(
            owned_repository<billing_mod::billing_invoice_record>(r),
            owned_repository<billing_mod::billing_subscription_record>(r),
            owned_repository<billing_mod::billing_refund_record>(r),
            owned_repository<billing_mod::billing_journal_record>(r),
            owned_repository<billing_mod::billing_payment_fact_record>(r));
    });

    di.singleton<billing_mod::payment_rail_registry>([](app::component_resolver& r) {
        namespace cfg = cnetboot::framework::config;
        auto registry = std::make_shared<billing_mod::payment_rail_registry>();
        const auto opts =
            r.get<app::options_monitor<cfg::billing_options>>(
                cfg::billing_section_name).current();
        auto http = r.shared<web::outbound_http_client>();
        billing_mod::gateway_http_transport gateway_transport =
            [http = std::move(http)](const billing_mod::gateway_http_request& req)
                -> cnetmod::task<std::expected<billing_mod::gateway_http_response, std::string>>
            {
                const auto resp = co_await http->send(web::outbound_http_request{
                    .method = req.method,
                    .url = req.url,
                    .headers = req.headers,
                    .body = req.body,
                    .allow_private_network = false,
                });
                if (!resp)
                    co_return std::unexpected{resp.error()};
                co_return billing_mod::gateway_http_response{
                    .status_code = resp->status_code,
                    .body = resp->body,
                };
            };
        if (opts->stripe.enabled)
        {
            registry->register_rail(std::make_shared<billing_mod::stripe_payment_rail>(
                billing_mod::stripe_rail_config{
                    .api_key = opts->stripe.api_key,
                    .webhook_secret = opts->stripe.webhook_secret,
                    .api_base_url = opts->stripe.api_base_url,
                    .tolerance_seconds = opts->stripe.tolerance_seconds,
                    .transport = gateway_transport,
                }));
            logger::info{"cnetboot: billing payment rail enabled: stripe"};
        }
        if (opts->alipay.enabled)
        {
            registry->register_rail(std::make_shared<billing_mod::alipay_payment_rail>(
                billing_mod::alipay_rail_config{
                    .app_id = opts->alipay.app_id,
                    .merchant_private_key_pem = opts->alipay.merchant_private_key_pem,
                    .alipay_public_key_pem = opts->alipay.alipay_public_key_pem,
                    .gateway_url = opts->alipay.gateway_url,
                    .transport = gateway_transport,
                }));
            logger::info{"cnetboot: billing payment rail enabled: alipay"};
        }
        if (opts->wechat_pay.enabled)
        {
            registry->register_rail(std::make_shared<billing_mod::wechat_pay_v3_rail>(
                billing_mod::wechat_pay_v3_config{
                    .mch_id = opts->wechat_pay.mch_id,
                    .app_id = opts->wechat_pay.app_id,
                    .api_v3_key = opts->wechat_pay.api_v3_key,
                    .api_base_url = opts->wechat_pay.api_base_url,
                    .transport = gateway_transport,
                }));
            logger::info{"cnetboot: billing payment rail enabled: wechat_pay"};
        }
        return registry;
    });

    di.singleton<billing_mod::billing_engine>([](app::component_resolver& r) {
        auto mapper = r.shared<billing_mod::billing_mapper>();
        auto capsule_sync = r.shared<saas::mysql_tenant_capsule_sync>();
        auto outbox_store = r.shared<cnetboot::framework::outbox::outbox_store>();
        auto mysql = r.shared<app::mysql_service>(primary_data_source);
        auto& rails = r.get<billing_mod::payment_rail_registry>();
        auto& capsules = r.get<saas::tenant_capsule_store>();
        auto& events = r.get<saas::event_spine>();

        auto engine = std::make_shared<billing_mod::billing_engine>(
            rails, &capsules, billing_mod::gas_credit_fn{}, &events);
        register_default_plans(*engine);

        engine->set_persistence_sink({
            .commit_checkout = [mapper, mysql](const auto& inv, const auto& sub, const auto& session) {
                return mapper->commit_checkout_tx(*mysql, inv, sub, session);
            },
            .begin_checkout = [mapper, mysql](const auto& inv, std::string_view url, bool replay) {
                return mapper->begin_checkout(*mysql, inv, url, replay);
            },
            .reserve_refund = [mapper, mysql](const auto& ref, const auto& inv) {
                return mapper->reserve_refund(*mysql, ref, inv);
            },
            .attach_receipt = [mapper, mysql](const auto& ref) {
                return mapper->attach_receipt(*mysql, ref);
            },
            .refund_by_key = [mapper, mysql](std::string_view tenant, std::string_view key) {
                return mapper->refund_by_key(tenant, key);
            },
            .commit_atomic = [mapper, mysql](const billing_mod::settlement_commit_bundle& bundle) {
                return mapper->commit_settlement_tx(*mysql, bundle);
            },
            .save_invoice = [mapper](const billing_mod::invoice_record& inv) {
                return mapper->save_invoice(inv);
            },
            .save_subscription = [mapper](const billing_mod::subscription_record& sub) {
                return mapper->save_subscription(sub);
            },
            .save_refund = [mapper](const billing_mod::refund_record& ref) {
                return mapper->save_refund(ref);
            },
            .append_journal = [mapper](const billing_mod::journal_entry& entry) {
                return mapper->append_journal(entry);
            },
            .save_capsule = [capsule_sync](const saas::tenant_capsule& cap) {
                return capsule_sync->save(cap);
            },
            .record_payment_fact = [mapper](const billing_mod::payment_fact& fact) {
                return mapper->record_payment_fact(fact);
            },
            .append_outbox = outbox_store
                ? std::function<cnetmod::task<std::expected<std::int64_t, std::string>>(
                    cnetboot::framework::outbox::outbox_event)>{
                    [outbox_store](cnetboot::framework::outbox::outbox_event ev) {
                        return outbox_store->append(std::move(ev));
                    }}
                : nullptr,
            .lookup_checkout = [mapper, mysql](std::string_view tenant, std::string_view key, std::string_view url) {
                return mapper->lookup_checkout(*mysql, tenant, key, url);
            },
            .load_invoice = [mapper](std::string_view invoice_id) {
                return mapper->find_invoice(invoice_id);
            },
            .load_subscription = [mapper](std::string_view subscription_id) {
                return mapper->find_subscription(subscription_id);
            },
            .load_refund = [mapper](std::string_view refund_id) {
                return mapper->find_refund(refund_id);
            },
        });
        return engine;
    });

    return {};
}

auto billing_module::compose(app::composition_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;
    auto capsules = di.shared<saas::tenant_capsule_store>();
    auto rails = di.shared<billing_mod::payment_rail_registry>();
    auto engine = di.shared<billing_mod::billing_engine>();
    auto openapi = di.shared<web::openapi_builder>();

    // Materialize ORM-backed billing mapper and retain references for cold-start hydration.
    mapper_ = di.shared<billing_mod::billing_mapper>();
    engine_ = engine;
    if (auto wiring = di.shared<durable_wiring_state>())
    {
        wiring->billing_metrics = [engine] { return engine->cache_metrics(); };
        wiring->durable_billing_store.store(true, std::memory_order_release);
    }

    scheduler_ = di.shared<cnetboot::framework::scheduler::distributed_job_scheduler>();
    if (scheduler_)
    {
        if (auto reg = scheduler_->register_job({
                .name = "billing-maintenance",
                .interval = std::chrono::seconds{60},
                .lock_ttl = std::chrono::seconds{30},
                .handler = [engine]() -> cnetmod::task<std::expected<void, std::string>>
                {
                    const auto settled = co_await engine->reconcile_open_invoices();
                    logger::debug{"cnetboot: billing-maintenance reconciled {} open invoices",
                        settled};
                    co_return {};
                },
            });
            !reg)
        {
            return std::unexpected{reg.error()};
        }
    }

    billing_mod::declare_billing_routes(context.routes, {
        .capsules = std::move(capsules),
        .rails = std::move(rails),
        .engine = std::move(engine),
        .openapi = std::move(openapi),
    });
    return {};
}

void billing_module::declare_offline_contract(const offline_contract_context& context) const
{
    auto rails = std::make_shared<billing_mod::payment_rail_registry>();
    auto engine = std::make_shared<billing_mod::billing_engine>(*rails, context.capsules.get());
    billing_mod::declare_billing_routes(context.routes, {
        .capsules = context.capsules,
        .rails = std::move(rails),
        .engine = std::move(engine),
        .openapi = context.openapi,
    });
}

auto billing_module::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    // Cold-start hydration: restore durable invoices, subscriptions, refunds, and dedup facts.
    if (mapper_ && engine_)
    {
        const auto snap = co_await mapper_->load_snapshot();
        if (snap)
        {
            engine_->hydrate(*snap);
            logger::info{
                "cnetboot: cold-start hydrated billing engine ({} invoices, {} subs, {} facts)",
                snap->invoices.size(), snap->subscriptions.size(), snap->processed_facts.size()};
        }
        else
        {
            logger::critical{"cnetboot: billing hydration failed: {}", snap.error()};
            co_return std::unexpected{std::make_error_code(std::errc::io_error)};
        }
    }

    if (scheduler_)
    {
        auto sched = scheduler_;
        auto& exec = runtime.executor();
        (void)runtime.spawn_managed(
            "cnetboot-billing-maintenance",
            [sched, engine = engine_, &exec](cnetmod::cancel_token& token)
                -> cnetmod::task<std::expected<void, std::error_code>>
            {
                while (!token.is_cancelled())
                {
                    if (!co_await exec.sleep(std::chrono::seconds{60}, token))
                        break;
                    if (engine) engine->trim_cache();
                    if (const auto run = co_await sched->run_once("billing-maintenance"); !run)
                        logger::warn{"cnetboot: billing-maintenance error: {}", run.error()};
                }
                co_return std::expected<void, std::error_code>{};
            });
    }
    co_return std::expected<void, std::error_code>{};
}

} // namespace cnetboot::bootstrap
