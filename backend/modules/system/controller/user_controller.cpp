module;

#include <cnetmod/json_codec.hpp>

module cnetboot.system.controller.user_controller;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.query;
import cnetboot.system.dto.user;
import cnetboot.system.service.user_service;

namespace cnetboot::system {

namespace web = cnetboot::framework::web;

void declare_user_routes(cnetmod::http::router& routes,
    user_service_resolver resolve_service,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    if (!resolve_service)
        throw std::invalid_argument{"user routes require a service resolver"};

    web::api_router api{routes, std::move(openapi)};
    api.get_json(
        {.path = "/api/system/users",
         .summary = "List users with pagination and optional username filter",
         .operation_id = "listSystemUsers",
         .tag = "system",
         .permission = "system:user:list"},
        [resolve = std::move(resolve_service)](cnetmod::http::request_context& request)
            -> cnetmod::task<web::typed_api_result<user_page_response>>
        {
            const auto query = request.query_string();
            const cnetboot::framework::pagination::page_request page{
                .page = web::query::integer(query, "page").value_or(1),
                .page_size = web::query::integer(query, "pageSize")
                                 .value_or(cnetboot::framework::pagination::default_page_size),
            };
            auto service = resolve(request);
            if (!service)
            {
                logger::error{"user service unavailable"};
                co_return std::unexpected{
                    cnetboot::framework::error::error_code::upstream_unavailable};
            }
            auto result = co_await (*service)->page(page,
                cnetmod::http::url_decode(cnetmod::http::parse_query_param(query, "userName")));
            if (!result)
                co_return std::unexpected{result.error()};
            co_return to_user_page_response(std::move(*result));
        });
}

} // namespace cnetboot::system
