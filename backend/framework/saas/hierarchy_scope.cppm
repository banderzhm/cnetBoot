/**
 * @brief Dual-axis SaaS hierarchy scope unifying Tenant Pyramid (HQ -> subsidiaries)
 *        and Intra-Tenant Department Pyramid (department tree + 5-level data scope)
 *        with explicit read/write separation.
 */
export module cnetboot.framework.saas.hierarchy_scope;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetboot.framework.error;

export namespace cnetboot::framework::saas {

enum class hierarchy_data_scope
{
    all,               ///< Full tenant visibility
    dept_and_children, ///< Own department + entire subordinate pyramid subtree
    dept_only,         ///< Own department only
    self_only,         ///< Caller-owned rows only
    custom,            ///< Explicit set of granted department IDs
};

struct tenant_node
{
    std::int64_t id{};
    std::string key;
    std::int64_t parent_id{0}; ///< 0 indicates a top-level root tenant (HQ)
    bool active{true};
};

struct department_node
{
    std::int64_t id{};
    std::int64_t tenant_id{};
    std::int64_t parent_id{0};
    bool active{true};
};

struct hierarchy_grant
{
    std::int64_t user_id{};
    std::int64_t tenant_id{};
    std::string tenant_key;
    std::int64_t dept_id{};
    hierarchy_data_scope data_scope{hierarchy_data_scope::self_only};
    bool can_read_child_tenants{false};  ///< HQ / regional parent read visibility over descendant tenants
    bool can_write_child_tenants{false}; ///< Delegated write management over descendant tenants
    bool can_write_child_depts{true};    ///< Whether dept_and_children allows writing subordinate depts
    std::vector<std::int64_t> custom_dept_ids{};
};

/**
 * @brief Immutable request-scoped dual-axis authorization snapshot.
 *
 * Bridges seamlessly to cnetmod::orm::tenant_scope + cnetmod::orm::data_permission_scope
 * AND to cnetboot::framework::web::resource_engine runtime guards.
 */
class hierarchy_scope
{
public:
    struct snapshot
    {
        std::int64_t user_id{};
        std::int64_t tenant_id{};
        std::string tenant_key;
        std::int64_t dept_id{};
        hierarchy_data_scope data_scope{hierarchy_data_scope::self_only};
        std::vector<std::int64_t> readable_tenant_ids;
        std::vector<std::int64_t> writable_tenant_ids;
        std::vector<std::int64_t> readable_dept_ids;
        std::vector<std::int64_t> writable_dept_ids;
    };

    explicit hierarchy_scope(snapshot state) noexcept;

    [[nodiscard]] auto user_id() const noexcept -> std::int64_t;
    [[nodiscard]] auto tenant_id() const noexcept -> std::int64_t;
    [[nodiscard]] auto tenant_key() const noexcept -> std::string_view;
    [[nodiscard]] auto dept_id() const noexcept -> std::int64_t;
    [[nodiscard]] auto data_scope() const noexcept -> hierarchy_data_scope;

    [[nodiscard]] auto readable_tenant_ids() const noexcept -> std::span<const std::int64_t>;
    [[nodiscard]] auto writable_tenant_ids() const noexcept -> std::span<const std::int64_t>;
    [[nodiscard]] auto readable_dept_ids() const noexcept -> std::span<const std::int64_t>;
    [[nodiscard]] auto writable_dept_ids() const noexcept -> std::span<const std::int64_t>;

    /// Fail-closed dual-axis read check (tenant pyramid AND department/owner pyramid).
    [[nodiscard]] auto can_read(
        std::int64_t row_tenant_id,
        std::int64_t row_dept_id = 0,
        std::int64_t row_owner_id = 0) const noexcept -> bool;

    /// Fail-closed dual-axis write check (strictly enforces writable tenant & dept sets).
    [[nodiscard]] auto can_write(
        std::int64_t row_tenant_id,
        std::int64_t row_dept_id = 0,
        std::int64_t row_owner_id = 0) const noexcept -> bool;

private:
    snapshot state_;
};

/**
 * @brief In-memory / cached dual-axis tree resolver for Tenant Pyramid and Department Pyramid.
 *
 * Resolves descendant subtrees with cycle protection and produces immutable
 * fail-closed hierarchy_scope snapshots.
 */
class hierarchy_directory
{
public:
    void upsert_tenant(tenant_node node);
    void upsert_department(department_node node);

    [[nodiscard]] auto find_tenant_by_key(std::string_view key) const -> std::optional<tenant_node>;

    [[nodiscard]] auto tenant_subtree(std::int64_t root_tenant_id) const -> std::vector<std::int64_t>;

    [[nodiscard]] auto department_subtree(std::int64_t tenant_id, std::int64_t root_dept_id) const
        -> std::vector<std::int64_t>;

    [[nodiscard]] auto resolve(const hierarchy_grant& grant) const
        -> std::expected<hierarchy_scope, cnetboot::framework::error::error_code>;

private:
    struct tree
    {
        std::map<std::int64_t, tenant_node> tenants;
        std::map<std::string, std::int64_t, std::less<>> keys;
        std::map<std::int64_t, department_node> departments;
        auto tenant_subtree(std::int64_t root) const -> std::vector<std::int64_t>;
        auto department_subtree(std::int64_t tenant, std::int64_t root) const -> std::vector<std::int64_t>;
    };
    cnetboot::framework::concurrency::published_state<tree> tree_;
};

} // namespace cnetboot::framework::saas
