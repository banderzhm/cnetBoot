module;

#include <cnetmod/json_codec.hpp>

module cnetboot.system.controller.authorization_controller;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.authorization;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.query;
import cnetboot.framework.web.schema_reflect;
import cnetboot.system.dto.authorization;

namespace cnetboot::system {

namespace web = cnetboot::framework::web;

void declare_authorization_routes(
    cnetmod::http::router& routes,
    std::shared_ptr<authorization_service> service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    if (openapi)
    {
        openapi->add_operation({
            .method = "GET",
            .path = "/api/system/users/:id/authorization",
            .summary = "Query roles and permissions for a user",
            .operation_id = "getUserAuthorization",
            .tags = {"system"},
            .requires_auth = true,
            .response_schema = web::json_schema_for<authorization_dto>(),
        });
    }

    web::api_router api{routes};
    api.raw_get(
        {.path = "/api/system/users/:id/authorization",
         .summary = "Query roles and permissions for a user",
         .operation_id = "getUserAuthorization",
         .tag = "system"},
        security::require_self_or_permission("id", "system:user:query",
            web::api_router::adapt_json(
                [service = std::move(service)](cnetmod::http::request_context& request)
                    -> cnetmod::task<web::typed_api_result<authorization_dto>>
                {
                    if (!service)
                        co_return std::unexpected{
                            cnetboot::framework::error::error_code::upstream_unavailable};
                    const auto id = web::query::path_id(request.param("id"));
                    if (!id)
                        co_return std::unexpected{
                            cnetboot::framework::error::error_code::request_invalid_argument};
                    auto result = co_await service->authorization(
                        static_cast<std::int64_t>(*id));
                    if (!result)
                        co_return std::unexpected{result.error()};
                    co_return std::move(*result);
                })));
}

} // namespace cnetboot::system
