module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetboot.billing.controller.billing_routes;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.mapper;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.payment_rails;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.config.saas_settings;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.openapi;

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

    di.singleton<billing_mod::billing_mapper>([](app::component_resolver& r) {
        return std::make_shared<billing_mod::billing_mapper>(
            owned_repository<billing_mod::billing_invoice_record>(r),
            owned_repository<billing_mod::billing_subscription_record>(r),
            owned_repository<billing_mod::billing_refund_record>(r),
            owned_repository<billing_mod::billing_journal_record>(r));
    });

    di.singleton<billing_mod::payment_rail_registry>([](app::component_resolver& r) {
        namespace cfg = cnetboot::framework::config;
        auto registry = std::make_shared<billing_mod::payment_rail_registry>();
        const auto opts =
            r.get<app::options_monitor<cfg::billing_options>>(
                cfg::billing_section_name).current();
        if (opts->stripe.enabled)
        {
            registry->register_rail(std::make_shared<billing_mod::stripe_payment_rail>(
                billing_mod::stripe_rail_config{
                    .api_key = opts->stripe.api_key,
                    .webhook_secret = opts->stripe.webhook_secret,
                    .api_base_url = opts->stripe.api_base_url,
                    .tolerance_seconds = opts->stripe.tolerance_seconds,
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
                }));
            logger::info{"cnetboot: billing payment rail enabled: wechat_pay"};
        }
        return registry;
    });

    di.singleton<billing_mod::billing_engine>([](app::component_resolver& r) {
        auto mapper = r.shared<billing_mod::billing_mapper>();
        auto capsule_sync = r.shared<saas::mysql_tenant_capsule_sync>();
        auto& rails = r.get<billing_mod::payment_rail_registry>();
        auto& capsules = r.get<saas::tenant_capsule_store>();
        auto& events = r.get<saas::event_spine>();

        auto engine = std::make_shared<billing_mod::billing_engine>(
            rails, &capsules, billing_mod::gas_credit_fn{}, &events);
        register_default_plans(*engine);

        engine->set_persistence_sink({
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

    // Materialize ORM-backed billing mapper so durable persistence is guaranteed.
    (void)di.shared<billing_mod::billing_mapper>();
    if (auto wiring = di.shared<durable_wiring_state>())
    {
        wiring->durable_billing_store.store(true, std::memory_order_release);
    }

    billing_mod::declare_billing_routes(context.routes, {
        .capsules = std::move(capsules),
        .rails = std::move(rails),
        .engine = std::move(engine),
        .openapi = std::move(openapi),
    });
    return {};
}

} // namespace cnetboot::bootstrap
