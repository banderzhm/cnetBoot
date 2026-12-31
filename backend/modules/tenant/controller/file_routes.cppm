/**
 * @brief Tenant-scoped file storage HTTP routes (single upload, multipart form,
 *        resumable multipart upload, HEAD probe, and RFC 9110 Range streaming download).
 */
export module cnetboot.tenant.controller.file_routes;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.web.openapi;

export namespace cnetboot::tenant {

struct file_routes_context
{
    std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store> capsules;
    std::shared_ptr<cnetboot::framework::storage::object_storage> storage;
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi;
    cnetboot::framework::web::route_mode mode{cnetboot::framework::web::route_mode::live};
};

void declare_file_routes(cnetmod::http::router& routes, file_routes_context context);

} // namespace cnetboot::tenant
