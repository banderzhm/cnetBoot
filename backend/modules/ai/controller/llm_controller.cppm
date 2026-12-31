export module cnetboot.ai.controller.llm_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.config.llm_settings;
import cnetboot.framework.web.openapi;

export namespace cnetboot::ai {


void declare_llm_routes(cnetmod::http::router& routes,
    std::shared_ptr<const cnetboot::framework::config::llm_directory> directory,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

} // namespace cnetboot::ai
