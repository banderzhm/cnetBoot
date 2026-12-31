module cnetboot.system.controller.user_controller;

import cnetboot.framework.web.api_router;

namespace cnetboot::system::detail {
auto user_page_spec() -> cnetboot::framework::web::api_route_spec
{
    return {
        .path = "/api/system/users",
        .summary = "List users with pagination and optional username filter",
        .operation_id = "listSystemUsers",
        .tag = "system",
        .permission = "system:user:list"
    };
}
} // namespace cnetboot::system::detail
