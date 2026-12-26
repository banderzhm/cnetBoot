module cnetboot.bootstrap.modules;

import std;
import cnetmod.application;
import cnetboot.billing.controller.billing_routes;
import cnetboot.billing.domain.records;
import cnetboot.billing.service.mysql_repository;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace billing_mod = cnetboot::billing;
namespace saas = cnetboot::framework::saas;
namespace web = cnetboot::framework::web;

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
        return std::make_shared<billing_mod::billing_engine>(
            r.get<billing_mod::payment_rail_registry>(),
            &r.get<saas::tenant_capsule_store>());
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
