module cnetboot.system.controller.role_controller;

import cnetboot.framework.web.api_router;

namespace cnetboot::system::detail {
auto role_page_spec() -> cnetboot::framework::web::api_route_spec
{
    return {
        .path = "/api/system/roles",
        .summary = "List system roles",
        .operation_id = "listSystemRoles",
        .tag = "system",
        .permission = "system:role:list"
    };
}
} // namespace cnetboot::system::detail
