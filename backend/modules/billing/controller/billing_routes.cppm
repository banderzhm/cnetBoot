
export module cnetboot.billing.controller.billing_routes;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.web.openapi;

export namespace cnetboot::billing {

struct billing_route_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<payment_rail_registry> rails;
    std::shared_ptr<billing_engine> engine;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    cnetboot::framework::web::route_mode mode{cnetboot::framework::web::route_mode::live};
};

void declare_billing_routes(cnetmod::http::router& routes,
    billing_route_context context);

} // namespace cnetboot::billing
