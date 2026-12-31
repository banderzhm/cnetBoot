export module cnetboot.tenant.controller.api_key_auth_middleware;

import std;
import cnetmod.protocol.http;
import cnetboot.tenant.service.api_key_service;

export namespace cnetboot::tenant {


/**
 * @brief Authenticates requests carrying X-API-Key (or Authorization: ApiKey ...).
 *
 * Binds current_user and tenant_context onto request_context on success,
 * rejects invalid/expired/revoked keys with 401, and falls through cleanly
 * when no API key header is present (allowing Bearer JWT to run next).
 */
[[nodiscard]] auto api_key_auth_middleware(std::shared_ptr<api_key_service> keys)
    -> cnetmod::http::middleware_fn;

} // namespace cnetboot::tenant
