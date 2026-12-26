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

auto billing_module::name() const -> std::string_view { return "billing"; }

auto billing_module::register_components(
    cnetmod::application::registration_context& context)
    -> std::expected<void, std::string>
{
    cnetmod::application::add_repository<cnetboot::billing::billing_invoice_record>(
        context.components, primary_source());
    cnetmod::application::add_repository<
        cnetboot::billing::billing_subscription_record>(
        context.components, primary_source());
    cnetmod::application::add_repository<cnetboot::billing::billing_refund_record>(
        context.components, primary_source());
    cnetmod::application::add_repository<cnetboot::billing::billing_journal_record>(
        context.components, primary_source());

    context.components.singleton<cnetboot::billing::mysql_billing_repository>(
        [](cnetmod::application::component_resolver& resolver) {
            return std::make_shared<cnetboot::billing::mysql_billing_repository>(
                owned_repository<cnetboot::billing::billing_invoice_record>(resolver),
                owned_repository<cnetboot::billing::billing_subscription_record>(
                    resolver),
                owned_repository<cnetboot::billing::billing_refund_record>(resolver),
                owned_repository<cnetboot::billing::billing_journal_record>(resolver));
        });

    context.components.singleton<cnetboot::billing::payment_rail_registry>(
        [](cnetmod::application::component_resolver&) {
            return std::make_shared<cnetboot::billing::payment_rail_registry>();
        });

    context.components.singleton<cnetboot::billing::billing_engine>(
        [](cnetmod::application::component_resolver& resolver) {
            auto& rails = resolver.get<cnetboot::billing::payment_rail_registry>();
            auto& capsules =
                resolver.get<cnetboot::framework::saas::tenant_capsule_store>();
            return std::make_shared<cnetboot::billing::billing_engine>(
                rails, &capsules);
        });

    return {};
}

auto billing_module::compose(cnetmod::application::composition_context& context)
    -> std::expected<void, std::string>
{
    auto capsules =
        context.components.shared<cnetboot::framework::saas::tenant_capsule_store>();
    auto rails =
        context.components.shared<cnetboot::billing::payment_rail_registry>();
    auto engine = context.components.shared<cnetboot::billing::billing_engine>();
    auto openapi =
        context.components.shared<cnetboot::framework::web::openapi_builder>();

    // Materialize ORM-backed billing repository so durable persistence is guaranteed.
    (void)context.components.shared<cnetboot::billing::mysql_billing_repository>();
    if (auto wiring = context.components.shared<durable_wiring_state>())
    {
        wiring->durable_billing_store.store(true, std::memory_order_release);
    }

    cnetboot::billing::declare_billing_routes(
        context.routes,
        cnetboot::billing::billing_route_context{
            .capsules = std::move(capsules),
            .rails = std::move(rails),
            .engine = std::move(engine),
            .openapi = std::move(openapi),
        });
    return {};
}

} // namespace cnetboot::bootstrap
