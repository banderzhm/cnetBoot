export module cnetboot.framework.security.jwt_security;

export import cnetboot.framework.security.jwt_session_store;
import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.orm;
import cnetboot.framework.error;
import cnetboot.framework.security.current_user;

export namespace cnetboot::security {

struct authenticated_context
{
    current_user user;
    cnetmod::orm::data_permission_scope data_permission;
};

using principal_loader = std::function<cnetmod::task<
    std::expected<authenticated_context, cnetboot::framework::error::error_code>>(
    std::int64_t)>;

/**
 * @brief Collaborators of the JWT middleware, resolved by the composition root.
 */
struct jwt_security_options
{
    /// Validated security.jwt settings; lives as long as the application host.
    const cnetmod::application::jwt_configuration* settings{};
    /// Host execution context used to verify signatures off the event loop.
    cnetmod::application::execution_context* executor{};
    std::shared_ptr<jwt_session_store> sessions;
    principal_loader load_principal;
    std::vector<std::string> trusted_proxies;

    std::chrono::seconds principal_cache_ttl{30};
};

/**
 * @brief Verifies JWTs once and propagates their principal through the request.
 *
 * Whether a route needs credentials is declared on the route through endpoint
 * metadata (allow_anonymous / optional_authentication). On optional routes a
 * presented but invalid token is rejected with 401 instead of silently
 * degrading to anonymous access. Failures answer with registered AUTH.* codes.
 */
[[nodiscard]] auto jwt_security(jwt_security_options options)
    -> cnetmod::http::middleware_fn;

} // namespace cnetboot::security
