module;

#include <cnetmod/json_codec.hpp>

module cnetboot.ai.controller.llm_routes;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.ai.dto;
import cnetboot.ai.service.llm_catalog;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.web.api_router;

namespace cnetboot::ai {

void declare_llm_routes(cnetmod::http::router& routes,
    std::shared_ptr<const cnetboot::framework::config::llm_directory> directory,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    namespace web = cnetboot::framework::web;
    if (!directory)
        throw std::invalid_argument{"llm routes require a directory snapshot"};

    web::api_router api{routes, std::move(openapi)};
    api.get_json(
        {.path = "/api/v1/llm/providers",
         .summary = "List configured LLM providers and available models",
         .operation_id = "listLlmProviders",
         .tag = "ai",
         .is_anonymous = true},
        [directory = std::move(directory)](cnetmod::http::request_context&)
            -> cnetmod::task<web::typed_api_result<dto::llm_catalog_response>>
        {
            co_return llm_catalog_dto(*directory);
        });
}

} // namespace cnetboot::ai
