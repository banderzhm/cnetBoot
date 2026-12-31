export module cnetboot.ai.controller.llm_controller;

import std;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.config.llm_settings;

export namespace cnetboot::ai {

void bind_llm(cnetboot::framework::web::service_api<const cnetboot::framework::config::llm_directory> api);

} // namespace cnetboot::ai
