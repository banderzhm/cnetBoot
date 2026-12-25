/**
 * @brief Zero-dependency TypeScript SDK emitter and interactive API docs renderer
 *        driven directly from the in-memory OpenAPI 3.1 operation registry.
 */
export module cnetboot.framework.web.ts_sdk_emitter;

import std;
import cnetboot.framework.web.openapi;

export namespace cnetboot::framework::web {

/// Emits a self-contained, strongly-typed TypeScript API client (interfaces + fetch class)
/// directly from an openapi_builder snapshot.
[[nodiscard]] auto emit_typescript_sdk(const openapi_builder& openapi) -> std::string;

/// Renders a lightweight zero-build interactive API documentation page pointing at spec_url.
[[nodiscard]] auto render_docs_html(std::string_view title,
    std::string_view spec_url = "/openapi.json") -> std::string;

} // namespace cnetboot::framework::web
