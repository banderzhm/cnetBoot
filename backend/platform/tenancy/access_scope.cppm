
export module cnetboot.framework.saas.access_scope;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::saas {

enum class data_scope_kind
{
    all,
    dept_tree,
    dept_only,
    self_only,
};

struct workspace_membership
{
    std::uint64_t user_id{};
    std::string tenant_id;
    std::string role{"member"};
    std::uint64_t dept_id{};
    std::set<std::uint64_t> allowed_dept_ids;
    data_scope_kind data_scope{data_scope_kind::self_only};
};

struct oidc_identity
{
    std::string provider; ///< e.g. "okta", "feishu", "dingtalk", "github"
    std::string subject;
    std::string email;
    bool email_verified{false};
};

struct workspace_invite
{
    std::string token;
    std::string tenant_id;
    std::string email;
    std::string role{"member"};
    std::uint64_t dept_id{};
    std::int64_t expires_at_ms{};
    bool accepted{false};
};

struct row_filter_spec
{
    std::string tenant_id;
    data_scope_kind kind{data_scope_kind::self_only};
    std::uint64_t user_id{};
    std::vector<std::uint64_t> dept_ids;
};

/**
 * @brief Unified B2B SaaS security context combining tenant_scope,
 *        multi-workspace membership, and row-level data scope.
 */
class access_scope
{
public:
    access_scope(tenant_scope tenant, workspace_membership membership) noexcept;

    [[nodiscard]] auto tenant() const noexcept -> const tenant_scope&;
    [[nodiscard]] auto tenant_id() const noexcept -> std::string_view;
    [[nodiscard]] auto membership() const noexcept -> const workspace_membership&;
    [[nodiscard]] auto user_id() const noexcept -> std::uint64_t;

    [[nodiscard]] auto can_access_row(std::uint64_t row_owner_id, std::uint64_t row_dept_id) const noexcept
        -> bool;

    [[nodiscard]] auto row_filter() const -> row_filter_spec;

private:
    tenant_scope tenant_;
    workspace_membership membership_;
};

class workspace_directory
{
public:
    auto upsert_membership(workspace_membership membership) -> cnetmod::task<void>;

    [[nodiscard]] auto list_user_workspaces(std::uint64_t user_id) const
        -> cnetmod::task<std::vector<workspace_membership>>;

    [[nodiscard]] auto resolve_access(
        const tenant_capsule_store& capsules,
        std::uint64_t user_id,
        std::string_view tenant_id) const
        -> cnetmod::task<std::expected<access_scope, cnetboot::framework::error::error_code>>;

    auto link_oidc(std::uint64_t user_id, oidc_identity identity) -> cnetmod::task<void>;

    [[nodiscard]] auto find_user_by_oidc(std::string_view provider, std::string_view subject) const
        -> cnetmod::task<std::optional<std::uint64_t>>;

    [[nodiscard]] static auto prepare_create_invite(
        const tenant_scope& scope,
        std::string email,
        std::string role,
        std::uint64_t dept_id,
        std::int64_t ttl_ms,
        std::int64_t now_ms = 0) -> workspace_invite;

    [[nodiscard]] auto create_invite(
        const tenant_scope& scope,
        std::string email,
        std::string role,
        std::uint64_t dept_id,
        std::int64_t ttl_ms,
        std::int64_t now_ms = 0) -> cnetmod::task<workspace_invite>;

    [[nodiscard]] auto accept_invite(std::string_view token, std::uint64_t user_id, std::int64_t now_ms = 0)
        -> cnetmod::task<std::expected<workspace_membership, cnetboot::framework::error::error_code>>;

    auto hydrate_invite(workspace_invite invite) -> cnetmod::task<void>;

private:
    mutable cnetmod::async_shared_mutex state_;
    std::map<std::pair<std::uint64_t, std::string>, workspace_membership, std::less<>> memberships_;
    std::map<std::pair<std::string, std::string>, std::uint64_t, std::less<>> oidc_links_;
    std::map<std::string, workspace_invite, std::less<>> invites_;
};

} // namespace cnetboot::framework::saas
