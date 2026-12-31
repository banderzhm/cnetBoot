module cnetboot.framework.saas.hierarchy_scope;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetboot.framework.error;

namespace cnetboot::framework::saas {
namespace {

using error_code = cnetboot::framework::error::error_code;

[[nodiscard]] auto contains_id(std::span<const std::int64_t> ids, std::int64_t target) noexcept -> bool
{
    return std::ranges::contains(ids, target);
}

void deduplicate_sorted(std::vector<std::int64_t>& ids)
{
    std::ranges::sort(ids);
    const auto [first, last] = std::ranges::unique(ids);
    ids.erase(first, last);
}

} // namespace

hierarchy_scope::hierarchy_scope(snapshot state) noexcept
    : state_{std::move(state)}
{}

auto hierarchy_scope::user_id() const noexcept -> std::int64_t
{
    return state_.user_id;
}
auto hierarchy_scope::tenant_id() const noexcept -> std::int64_t
{
    return state_.tenant_id;
}
auto hierarchy_scope::tenant_key() const noexcept -> std::string_view
{
    return state_.tenant_key;
}
auto hierarchy_scope::dept_id() const noexcept -> std::int64_t
{
    return state_.dept_id;
}
auto hierarchy_scope::data_scope() const noexcept -> hierarchy_data_scope
{
    return state_.data_scope;
}

auto hierarchy_scope::readable_tenant_ids() const noexcept -> std::span<const std::int64_t>
{
    return state_.readable_tenant_ids;
}

auto hierarchy_scope::writable_tenant_ids() const noexcept -> std::span<const std::int64_t>
{
    return state_.writable_tenant_ids;
}

auto hierarchy_scope::readable_dept_ids() const noexcept -> std::span<const std::int64_t>
{
    return state_.readable_dept_ids;
}

auto hierarchy_scope::writable_dept_ids() const noexcept -> std::span<const std::int64_t>
{
    return state_.writable_dept_ids;
}

auto hierarchy_scope::can_read(
    std::int64_t row_tenant_id,
    std::int64_t row_dept_id,
    std::int64_t row_owner_id) const noexcept -> bool
{
    if (!contains_id(state_.readable_tenant_ids, row_tenant_id))
        return false;

    switch (state_.data_scope)
    {
        case hierarchy_data_scope::all:
            return true;
        case hierarchy_data_scope::dept_and_children:
        case hierarchy_data_scope::dept_only:
        case hierarchy_data_scope::custom:
            return row_dept_id > 0 && contains_id(state_.readable_dept_ids, row_dept_id);
        case hierarchy_data_scope::self_only:
            return row_owner_id > 0 && row_owner_id == state_.user_id;
    }
    return false;
}

auto hierarchy_scope::can_write(
    std::int64_t row_tenant_id,
    std::int64_t row_dept_id,
    std::int64_t row_owner_id) const noexcept -> bool
{
    if (!contains_id(state_.writable_tenant_ids, row_tenant_id))
        return false;

    switch (state_.data_scope)
    {
        case hierarchy_data_scope::all:
            return true;
        case hierarchy_data_scope::dept_and_children:
        case hierarchy_data_scope::dept_only:
        case hierarchy_data_scope::custom:
            return row_dept_id > 0 && contains_id(state_.writable_dept_ids, row_dept_id);
        case hierarchy_data_scope::self_only:
            return row_owner_id > 0 && row_owner_id == state_.user_id;
    }
    return false;
}

void hierarchy_directory::upsert_tenant(tenant_node node)
{
    if (node.id <= 0)
        return;
    tree_.update([&](tree& next) {
        if (auto old = next.tenants.find(node.id); old != next.tenants.end() && old->second.key != node.key)
        {
            auto key = next.keys.find(old->second.key);
            if (key != next.keys.end() && key->second == node.id)
                next.keys.erase(key);
        }
        if (!node.key.empty())
            next.keys[node.key] = node.id;
        next.tenants[node.id] = node;
    });
}

void hierarchy_directory::upsert_department(department_node node)
{
    if (node.id <= 0 || node.tenant_id <= 0)
        return;
    tree_.update([&](tree& next) { next.departments[node.id] = node; });
}

auto hierarchy_directory::find_tenant_by_key(std::string_view key) const -> std::optional<tenant_node>
{
    const auto view = tree_.read();
    const auto it = view->keys.find(key);
    if (it == view->keys.end())
        return std::nullopt;
    const auto node_it = view->tenants.find(it->second);
    if (node_it == view->tenants.end() || !node_it->second.active)
        return std::nullopt;
    return node_it->second;
}

auto hierarchy_directory::tenant_subtree(std::int64_t root) const -> std::vector<std::int64_t>
{
    return tree_.read()->tenant_subtree(root);
}

auto hierarchy_directory::department_subtree(std::int64_t tenant, std::int64_t root) const
    -> std::vector<std::int64_t>
{
    return tree_.read()->department_subtree(tenant, root);
}

auto hierarchy_directory::tree::tenant_subtree(std::int64_t root_tenant_id) const
    -> std::vector<std::int64_t>
{
    const auto root_it = tenants.find(root_tenant_id);
    if (root_it == tenants.end() || !root_it->second.active)
        return {};

    std::vector<std::int64_t> result;
    std::set<std::int64_t> visited;
    std::queue<std::int64_t> q;
    q.push(root_tenant_id);
    visited.insert(root_tenant_id);

    while (!q.empty())
    {
        const auto current = q.front();
        q.pop();
        result.push_back(current);
        for (const auto& [id, node] : tenants)
        {
            if (node.active && node.parent_id == current && visited.insert(id).second)
                q.push(id);
        }
    }
    deduplicate_sorted(result);
    return result;
}

auto hierarchy_directory::tree::department_subtree(std::int64_t tenant_id, std::int64_t root_dept_id) const
    -> std::vector<std::int64_t>
{
    const auto root_it = departments.find(root_dept_id);
    if (root_it == departments.end() || !root_it->second.active || root_it->second.tenant_id != tenant_id)
        return {};

    std::vector<std::int64_t> result;
    std::set<std::int64_t> visited;
    std::queue<std::int64_t> q;
    q.push(root_dept_id);
    visited.insert(root_dept_id);

    while (!q.empty())
    {
        const auto current = q.front();
        q.pop();
        result.push_back(current);
        for (const auto& [id, node] : departments)
        {
            if (node.active && node.tenant_id == tenant_id && node.parent_id == current &&
                visited.insert(id).second)
                q.push(id);
        }
    }
    deduplicate_sorted(result);
    return result;
}

auto hierarchy_directory::resolve(const hierarchy_grant& grant) const
    -> std::expected<hierarchy_scope, error_code>
{
    if (grant.tenant_id <= 0)
        return std::unexpected{error_code::tenant_invalid};

    std::vector<std::int64_t> readable_tenants;
    std::vector<std::int64_t> writable_tenants;
    std::string resolved_key = grant.tenant_key;

    const auto view = tree_.read();
    {
        const auto it = view->tenants.find(grant.tenant_id);
        if (it == view->tenants.end() || !it->second.active)
            return std::unexpected{error_code::tenant_invalid};
        if (resolved_key.empty())
            resolved_key = it->second.key;
    }

    if (grant.can_read_child_tenants)
        readable_tenants = view->tenant_subtree(grant.tenant_id);
    else
        readable_tenants = {grant.tenant_id};

    if (grant.can_write_child_tenants)
        writable_tenants = view->tenant_subtree(grant.tenant_id);
    else
        writable_tenants = {grant.tenant_id};

    std::vector<std::int64_t> readable_depts;
    std::vector<std::int64_t> writable_depts;

    switch (grant.data_scope)
    {
        case hierarchy_data_scope::all:
            break;
        case hierarchy_data_scope::dept_and_children:
            if (grant.dept_id > 0)
            {
                readable_depts = view->department_subtree(grant.tenant_id, grant.dept_id);
                writable_depts = grant.can_write_child_depts ? readable_depts
                                                             : std::vector<std::int64_t>{grant.dept_id};
            }
            break;
        case hierarchy_data_scope::dept_only:
            if (grant.dept_id > 0)
            {
                readable_depts = {grant.dept_id};
                writable_depts = {grant.dept_id};
            }
            break;
        case hierarchy_data_scope::custom:
            readable_depts = grant.custom_dept_ids;
            deduplicate_sorted(readable_depts);
            writable_depts = readable_depts;
            break;
        case hierarchy_data_scope::self_only:
            break;
    }

    return hierarchy_scope{hierarchy_scope::snapshot{
        .user_id = grant.user_id,
        .tenant_id = grant.tenant_id,
        .tenant_key = std::move(resolved_key),
        .dept_id = grant.dept_id,
        .data_scope = grant.data_scope,
        .readable_tenant_ids = std::move(readable_tenants),
        .writable_tenant_ids = std::move(writable_tenants),
        .readable_dept_ids = std::move(readable_depts),
        .writable_dept_ids = std::move(writable_depts),
    }};
}

} // namespace cnetboot::framework::saas
