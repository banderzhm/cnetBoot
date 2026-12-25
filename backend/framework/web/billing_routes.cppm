
export module cnetboot.framework.web.billing_routes;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.billing.payment_rail;
import cnetboot.framework.billing.settlement_engine;
import cnetboot.framework.web.openapi;

export namespace cnetboot::framework::web {


struct billing_route_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<cnetboot::framework::billing::payment_rail_registry> rails;
    std::shared_ptr<cnetboot::framework::billing::billing_engine> engine;
    std::shared_ptr<openapi_builder> openapi;
};


void declare_billing_routes(cnetmod::http::router& routes,
    billing_route_context context);

} // namespace cnetboot::framework::web
