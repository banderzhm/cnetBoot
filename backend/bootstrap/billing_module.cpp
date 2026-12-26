module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetboot.billing.controller.billing_routes;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.domain.records;
import cnetboot.billing.service.mysql_repository;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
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

auto billing_module::register_components(app::registration_context& context)
    -> std::expected<void, std::string>
{
    auto& di = context.components;

    app::add_repository<billing_mod::billing_invoice_record>(di, primary_source());
    app::add_repository<billing_mod::billing_subscription_record>(di, primary_source());
    app::add_repository<billing_mod::billing_refund_record>(di, primary_source());
    app::add_repository<billing_mod::billing_journal_record>(di, primary_source());

    di.singleton<billing_mod::mysql_billing_repository>([](app::component_resolver& r) {
        return std::make_shared<billing_mod::mysql_billing_repository>(
            owned_repository<billing_mod::billing_invoice_record>(r),
            owned_repository<billing_mod::billing_subscription_record>(r),
            owned_repository<billing_mod::billing_refund_record>(r),
            owned_repository<billing_mod::billing_journal_record>(r));
    });

    di.singleton<billing_mod::payment_rail_registry>([](app::component_resolver&) {
        return std::make_shared<billing_mod::payment_rail_registry>();
    });

    di.singleton<billing_mod::billing_engine>([](app::component_resolver& r) {
        auto repo = r.shared<billing_mod::mysql_billing_repository>();
        auto capsule_sync = r.shared<saas::mysql_tenant_capsule_sync>();
        auto& rails = r.get<billing_mod::payment_rail_registry>();
        auto& capsules = r.get<saas::tenant_capsule_store>();
        auto& events = r.get<saas::event_spine>();

        auto engine = std::make_shared<billing_mod::billing_engine>(
            rails, &capsules, billing_mod::gas_credit_fn{}, &events);
        register_default_plans(*engine);

        engine->set_persistence_sink({
            .save_invoice = [repo](const billing_mod::invoice_record& inv) {
                return repo->save_invoice(inv);
            },
            .save_subscription = [repo](const billing_mod::subscription_record& sub) {
                return repo->save_subscription(sub);
            },
            .save_refund = [repo](const billing_mod::refund_record& ref) {
                return repo->save_refund(ref);
            },
            .append_journal = [repo](const billing_mod::journal_entry& entry) {
                return repo->append_journal(entry);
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

    // Materialize ORM-backed billing repository so durable persistence is guaranteed.
    (void)di.shared<billing_mod::mysql_billing_repository>();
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
