module cnetboot.ai.controller.llm_controller;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.ai.dto.llm_dto;
import cnetboot.ai.service.llm_catalog;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;

namespace cnetboot::ai {

namespace {
namespace web = cnetboot::framework::web;

auto providers(const cnetboot::framework::config::llm_directory& directory)
    -> cnetmod::task<web::typed_api_result<dto::llm_catalog_response>>
{
    co_return llm_catalog_dto(directory);
}
} // namespace

void declare_llm_routes(cnetmod::http::router& routes,
    std::shared_ptr<const cnetboot::framework::config::llm_directory> directory,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    web::service_api api{web::api_router{routes, std::move(openapi)}, std::move(directory)};
    api.get<&providers>(
        {.path = "/api/v1/llm/providers",
         .summary = "List configured LLM providers and available models",
         .operation_id = "listLlmProviders",
         .tag = "ai",
         .is_anonymous = true});
}

} // namespace cnetboot::ai
