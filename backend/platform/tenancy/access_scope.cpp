
module cnetboot.framework.saas.access_scope;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetmod.security.jwt;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;

namespace cnetboot::framework::saas {
namespace {

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::now_ms;

} // namespace

access_scope::access_scope(tenant_scope tenant, workspace_membership membership) noexcept
    : tenant_{std::move(tenant)},
      membership_{std::move(membership)}
{}

auto access_scope::tenant() const noexcept -> const tenant_scope&
{
    return tenant_;
}
auto access_scope::tenant_id() const noexcept -> std::string_view
{
    return tenant_.tenant_id();
}
auto access_scope::membership() const noexcept -> const workspace_membership&
{
    return membership_;
}
auto access_scope::user_id() const noexcept -> std::uint64_t
{
    return membership_.user_id;
}

auto access_scope::can_access_row(std::uint64_t row_owner_id, std::uint64_t row_dept_id) const noexcept
    -> bool
{
    if (tenant_.is_system_admin())
        return true;

    switch (membership_.data_scope)
    {
        case data_scope_kind::all:
            return true;
        case data_scope_kind::dept_tree:
            return row_dept_id == membership_.dept_id || membership_.allowed_dept_ids.contains(row_dept_id);
        case data_scope_kind::dept_only:
            return row_dept_id != 0 && row_dept_id == membership_.dept_id;
        case data_scope_kind::self_only:
            return row_owner_id != 0 && row_owner_id == membership_.user_id;
    }
    return false;
}

auto access_scope::row_filter() const -> row_filter_spec
{
    row_filter_spec spec{
        .tenant_id = std::string{tenant_.tenant_id()},
        .kind = tenant_.is_system_admin() ? data_scope_kind::all : membership_.data_scope,
        .user_id = membership_.user_id,
    };
    if (spec.kind == data_scope_kind::dept_only && membership_.dept_id != 0)
    {
        spec.dept_ids.push_back(membership_.dept_id);
    }
    else if (spec.kind == data_scope_kind::dept_tree)
    {
        if (membership_.dept_id != 0)
            spec.dept_ids.push_back(membership_.dept_id);
        for (const auto id : membership_.allowed_dept_ids)
            if (id != membership_.dept_id)
                spec.dept_ids.push_back(id);
    }
    return spec;
}

auto workspace_directory::upsert_membership(workspace_membership membership) -> cnetmod::task<void>
{
    if (membership.user_id == 0 || membership.tenant_id.empty())
        co_return;
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    const auto key = std::pair{membership.user_id, membership.tenant_id};
    memberships_[key] = std::move(membership);
}

auto workspace_directory::list_user_workspaces(std::uint64_t user_id) const
    -> cnetmod::task<std::vector<workspace_membership>>
{
    co_await state_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
    std::vector<workspace_membership> result;
    for (const auto& [key, item] : memberships_)
        if (key.first == user_id)
            result.push_back(item);
    co_return result;
}

auto workspace_directory::resolve_access(
    const tenant_capsule_store& capsules,
    std::uint64_t user_id,
    std::string_view tenant_id) const -> cnetmod::task<std::expected<access_scope, error_code>>
{
    auto scope = tenant_scope_issuer::issue_from_store(capsules, tenant_id);
    if (!scope)
        co_return std::unexpected{error_code::tenant_invalid};

    co_await state_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
    const auto it = memberships_.find(std::pair{user_id, std::string{tenant_id}});
    if (it == memberships_.end())
        co_return std::unexpected{error_code::auth_forbidden};

    co_return access_scope{std::move(*scope), it->second};
}

auto workspace_directory::link_oidc(std::uint64_t user_id, oidc_identity identity) -> cnetmod::task<void>
{
    if (user_id == 0 || identity.provider.empty() || identity.subject.empty())
        co_return;
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    oidc_links_[std::pair{std::move(identity.provider), std::move(identity.subject)}] = user_id;
}

auto workspace_directory::find_user_by_oidc(std::string_view provider, std::string_view subject) const
    -> cnetmod::task<std::optional<std::uint64_t>>
{
    co_await state_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
    const auto it = oidc_links_.find(std::pair{std::string{provider}, std::string{subject}});
    co_return it != oidc_links_.end() ? std::optional{it->second} : std::nullopt;
}

auto workspace_directory::prepare_create_invite(
    const tenant_scope& scope,
    std::string email,
    std::string role,
    std::uint64_t dept_id,
    std::int64_t ttl_ms,
    std::int64_t now_ms) -> workspace_invite
{
    const auto now = now_ms > 0 ? now_ms : cnetboot::framework::now_ms();
    workspace_invite invite{
        .token = "inv_" + cnetmod::security::generate_secure_token(32),
        .tenant_id = std::string{scope.tenant_id()},
        .email = std::move(email),
        .role = std::move(role),
        .dept_id = dept_id,
        .expires_at_ms = ttl_ms > 0 ? now + ttl_ms : 0,
    };
    return invite;
}

auto workspace_directory::create_invite(
    const tenant_scope& scope,
    std::string email,
    std::string role,
    std::uint64_t dept_id,
    std::int64_t ttl_ms,
    std::int64_t now_ms) -> cnetmod::task<workspace_invite>
{
    auto invite = prepare_create_invite(scope, std::move(email), std::move(role), dept_id, ttl_ms, now_ms);
    co_await hydrate_invite(invite);
    co_return invite;
}

auto workspace_directory::accept_invite(std::string_view token, std::uint64_t user_id, std::int64_t now_ms)
    -> cnetmod::task<std::expected<workspace_membership, error_code>>
{
    if (user_id == 0 || token.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto now = now_ms > 0 ? now_ms : cnetboot::framework::now_ms();
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    const auto it = invites_.find(token);
    if (it == invites_.end() || it->second.accepted)
        co_return std::unexpected{error_code::auth_token_invalid};
    if (it->second.expires_at_ms > 0 && now >= it->second.expires_at_ms)
        co_return std::unexpected{error_code::auth_token_expired};

    workspace_membership membership{
        .user_id = user_id,
        .tenant_id = it->second.tenant_id,
        .role = it->second.role,
        .dept_id = it->second.dept_id,
        .data_scope = data_scope_kind::dept_only,
    };
    memberships_[std::pair{user_id, membership.tenant_id}] = membership;
    it->second.accepted = true;
    co_return membership;
}

auto workspace_directory::hydrate_invite(workspace_invite invite) -> cnetmod::task<void>
{
    if (invite.token.empty())
        co_return;
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    invites_[invite.token] = std::move(invite);
}

} // namespace cnetboot::framework::saas
