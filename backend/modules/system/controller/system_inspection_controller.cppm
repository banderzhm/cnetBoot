export module cnetboot.system.controller.system_inspection_controller;

import std;
import cnetboot.framework.web.openapi;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.security.jwt_security;
import cnetboot.system.service.login_history_service;
import cnetboot.system.service.system_inspection_service;

export namespace cnetboot::system {

struct system_runtime_setting
{
    std::string key;
    std::string value;
};

using system_inspection_service_resolver = std::function<std::expected<
    std::shared_ptr<system_inspection_service>, cnetboot::framework::error::error_code>(
    const cnetmod::http::request_context&)>;

void declare_system_inspection_routes(cnetmod::http::router& routes,
    system_inspection_service_resolver resolve_service,
    std::shared_ptr<cnetboot::security::jwt_session_store> sessions,
    std::shared_ptr<login_history_service> login_history,
    std::vector<system_runtime_setting> settings,
    std::shared_ptr<cnetboot::framework::web::openapi_builder> openapi = {});

} // namespace cnetboot::system
