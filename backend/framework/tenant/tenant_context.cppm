module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Request-scoped multi-tenant context propagation and cache key scoping.
 */
export module cnetboot.framework.tenant;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;

export namespace cnetboot::framework::tenant {

struct tenant_options
{
    bool enabled{true};
    bool require_header{false};
    std::string header_name{"X-Tenant-ID"};
    std::string default_tenant{"default"};
};

struct tenant_context
{
    std::string tenant_id{"default"};
    bool from_header{false};
};

[[nodiscard]] auto is_valid_tenant_id(std::string_view tenant_id) noexcept -> bool;

[[nodiscard]] auto validate_tenant_options(const tenant_options& options)
    -> std::expected<void, std::string>;

[[nodiscard]] auto scoped_cache_key(
    std::string_view tenant_id, std::string_view key) -> std::string;

[[nodiscard]] auto current_tenant(const cnetmod::http::request_context& request)
    -> std::string_view;

[[nodiscard]] auto tenant_middleware(tenant_options options = {})
    -> cnetmod::http::middleware_fn;

} // namespace cnetboot::framework::tenant

CNETMOD_JSON(cnetboot::framework::tenant::tenant_options,
    CNETMOD_JSON_FIELD(enabled),
    CNETMOD_JSON_FIELD(require_header),
    CNETMOD_JSON_FIELD(header_name),
    CNETMOD_JSON_FIELD(default_tenant))
