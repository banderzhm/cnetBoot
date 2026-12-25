module cnetboot.ai.controller.llm_routes;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.ai.service.llm_catalog;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.web.api_router;

namespace cnetboot::ai {

void declare_llm_routes(cnetmod::http::router& routes,
    std::shared_ptr<const cnetboot::framework::config::llm_directory> directory,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi)
{
    if (!directory)
        throw std::invalid_argument{"llm routes require a directory snapshot"};

    cnetboot::framework::web::api_router api{routes, std::move(openapi)};
    api.get_json(
        {.path = "/api/v1/llm/providers",
         .summary = "List configured LLM providers and available models",
         .operation_id = "listLlmProviders",
         .tag = "ai",
         .is_anonymous = true},
        [directory = std::move(directory)](cnetmod::http::request_context&)
            -> cnetmod::task<cnetboot::framework::web::api_result>
        {
            co_return llm_catalog_document(*directory);
        });
}

} // namespace cnetboot::ai
