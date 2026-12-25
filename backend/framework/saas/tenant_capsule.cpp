
module cnetboot.framework.saas.tenant_capsule;

import std;

namespace cnetboot::framework::saas {

auto tenant_capsule::allows_model(std::string_view model) const noexcept -> bool
{
    if (allowed_models.empty())
        return true;
    return std::ranges::any_of(allowed_models,
        [model](std::string_view item) noexcept { return item == model; });
}

auto tenant_capsule::allows_feature(std::string_view flag) const noexcept -> bool
{
    return features.contains(flag);
}

auto tenant_capsule::clamp_thinking_budget(int requested) const noexcept -> int
{
    if (max_thinking_budget <= 0)
        return requested;
    return std::min(requested, max_thinking_budget);
}

tenant_scope::tenant_scope(std::shared_ptr<const tenant_capsule> capsule,
    bool system_admin) noexcept
    : capsule_{std::move(capsule)},
      system_admin_{system_admin}
{
}

auto tenant_scope::tenant_id() const noexcept -> std::string_view
{
    return capsule_->tenant_id;
}

auto tenant_scope::capsule() const noexcept -> const tenant_capsule&
{
    return *capsule_;
}

auto tenant_scope::is_system_admin() const noexcept -> bool
{
    return system_admin_;
}

auto tenant_scope::scoped_key(std::string_view key) const -> std::string
{
    return std::format("tenant:{}:{}", capsule_->tenant_id, key);
}

void tenant_capsule_store::put(tenant_capsule capsule)
{
    if (capsule.tenant_id.empty())
        return;
    auto entry = std::make_shared<const tenant_capsule>(std::move(capsule));
    std::unique_lock lock{mutex_};
    capsules_[entry->tenant_id] = std::move(entry);
}

void tenant_capsule_store::invalidate(std::string_view tenant_id)
{
    std::unique_lock lock{mutex_};
    if (const auto it = capsules_.find(tenant_id); it != capsules_.end())
        capsules_.erase(it);
}

auto tenant_capsule_store::find(std::string_view tenant_id) const
    -> std::shared_ptr<const tenant_capsule>
{
    std::shared_lock lock{mutex_};
    const auto it = capsules_.find(tenant_id);
    return it != capsules_.end() ? it->second : nullptr;
}

auto tenant_scope_issuer::issue(std::shared_ptr<const tenant_capsule> capsule)
    -> std::optional<tenant_scope>
{
    if (!capsule || capsule->tenant_id.empty())
        return std::nullopt;
    return tenant_scope{std::move(capsule), false};
}

auto tenant_scope_issuer::issue_from_store(const tenant_capsule_store& store,
    std::string_view tenant_id) -> std::optional<tenant_scope>
{
    return issue(store.find(tenant_id));
}

auto tenant_scope_issuer::issue_system_admin(std::string actor_id) -> tenant_scope
{
    auto capsule = std::make_shared<tenant_capsule>(tenant_capsule{
        .tenant_id = std::move(actor_id),
        .plan = "system_admin",
        .allow_thinking = true,
        .allow_fast_mode = true,
        .max_concurrent_streams = 1024,
        .gas_exempt = true,
    });
    return tenant_scope{std::move(capsule), true};
}

} // namespace cnetboot::framework::saas
