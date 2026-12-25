/**
 * @brief Route authentication policy helpers (anonymous / optional identity).
 */
export module cnetboot.framework.web.route_handler;

import cnetmod.protocol.http;

export namespace cnetboot::framework::web {

/**
 * @brief Metadata of a route reachable without credentials.
 */
[[nodiscard]] inline auto anonymous() -> cnetmod::http::endpoint_metadata
{
    return cnetmod::http::endpoint_metadata{cnetmod::http::allow_anonymous{}};
}

/**
 * @brief Metadata of a public route that binds the caller when a valid token
 *        is presented (for example, a public profile with personalized data).
 */
[[nodiscard]] inline auto optional_identity() -> cnetmod::http::endpoint_metadata
{
    return cnetmod::http::endpoint_metadata{
        cnetmod::http::optional_authentication{}};
}

} // namespace cnetboot::framework::web
