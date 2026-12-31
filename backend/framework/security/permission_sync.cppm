/**
 * @brief Route-driven RBAC permission catalog extractor, boot-time security
 *        verifier, and idempotent permission seed generator.
 */
export module cnetboot.framework.security.permission_sync;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.http;

export namespace cnetboot::security {

struct permission_descriptor
{
    std::string code;
    std::vector<std::string> endpoints; ///< e.g. "POST /api/v1/billing/checkout"
};

struct route_security_audit
{
    std::size_t total_routes{};
    std::size_t anonymous_routes{};
    std::size_t rbac_routes{};
    std::size_t authenticated_only_routes{};
    std::vector<std::string> duplicate_routes;

    [[nodiscard]] auto ok() const noexcept -> bool
    {
        return duplicate_routes.empty();
    }
};

/// Extracts the deduplicated, lexicographically sorted catalog of RBAC permissions
/// declared across all registered HTTP endpoints (including resource_engine routes).
[[nodiscard]] auto extract_permission_catalog(const cnetmod::http::router& routes)
    -> std::vector<permission_descriptor>;

/// Performs a boot-time security & uniqueness audit on all registered routes.
[[nodiscard]] auto verify_route_security(const cnetmod::http::router& routes)
    -> route_security_audit;

/// Renders idempotent SQL statements (`INSERT IGNORE INTO sys_menu`) for every
/// discovered permission code so database permission tables never drift from code.
[[nodiscard]] auto render_permission_seed_sql(
    const std::vector<permission_descriptor>& catalog) -> std::string;

[[nodiscard]] auto sync_mysql_permissions(const cnetmod::http::router& routes,
    cnetmod::application::mysql_service& mysql)
    -> cnetmod::task<std::expected<std::size_t, std::string>>;

/// Pluggable async sink for synchronizing discovered permissions into a backing store.
using permission_upsert_fn = std::function<cnetmod::task<std::expected<void, std::string>>(
    const permission_descriptor&)>;

/// Synchronizes every extracted permission into the target store idempotently.
[[nodiscard]] auto sync_permissions(const cnetmod::http::router& routes,
    permission_upsert_fn upsert) -> cnetmod::task<std::expected<std::size_t, std::string>>;

} // namespace cnetboot::security
