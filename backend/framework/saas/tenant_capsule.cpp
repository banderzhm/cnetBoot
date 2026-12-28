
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

tenant_capsule_store::tenant_capsule_store()
    : snapshot_{std::make_shared<const snapshot_map>()}
{
}

auto tenant_capsule_store::load_snapshot() const -> std::shared_ptr<const snapshot_map>
{
    std::lock_guard lock{write_mutex_};
    return snapshot_;
}

void tenant_capsule_store::put(tenant_capsule capsule)
{
    if (capsule.tenant_id.empty())
        return;
    auto entry = std::make_shared<const tenant_capsule>(std::move(capsule));
    std::lock_guard lock{write_mutex_};
    const auto next_ver = version_.load(std::memory_order_relaxed) + 1;
    auto next = std::make_shared<snapshot_map>(*snapshot_);
    put_versions_[entry->tenant_id] = next_ver;
    (*next)[entry->tenant_id] = std::move(entry);
    snapshot_ = std::move(next);
    version_.store(next_ver, std::memory_order_release);
}

void tenant_capsule_store::replace_all(std::vector<tenant_capsule> capsules,
    std::uint64_t expected_base_version)
{
    // Build the full immutable snapshot map outside write_mutex_ in O(N log N)
    // instead of O(N^2) per-item COW copies.
    auto next = std::make_shared<snapshot_map>();
    for (auto& capsule : capsules)
    {
        if (capsule.tenant_id.empty())
            continue;
        auto entry = std::make_shared<const tenant_capsule>(std::move(capsule));
        next->insert_or_assign(entry->tenant_id, std::move(entry));
    }

    std::lock_guard lock{write_mutex_};
    const auto current_ver = version_.load(std::memory_order_relaxed);
    const auto next_ver = current_ver + 1;

    // Uncontended fast path: zero map traversal under lock when no concurrent put() occurred.
    if (expected_base_version != 0 && expected_base_version == current_ver)
    {
        put_versions_.clear();
        snapshot_ = std::move(next);
        version_.store(next_ver, std::memory_order_release);
        return;
    }

    // Conflict merge path: preserve both newer versions of existing tenants AND
    // newly created tenants inserted via put() after expected_base_version.
    if (snapshot_)
    {
        for (const auto& [tid, current] : *snapshot_)
        {
            if (const auto it = next->find(tid); it != next->end())
            {
                if (current->version > it->second->version)
                    it->second = current;
            }
            else if (expected_base_version != 0)
            {
                if (const auto pv = put_versions_.find(tid);
                    pv != put_versions_.end() && pv->second > expected_base_version)
                {
                    next->emplace(tid, current);
                }
            }
        }
    }
    snapshot_ = std::move(next);
    version_.store(next_ver, std::memory_order_release);
}

void tenant_capsule_store::invalidate(std::string_view tenant_id)
{
    std::lock_guard lock{write_mutex_};
    if (!snapshot_->contains(tenant_id))
        return;
    auto next = std::make_shared<snapshot_map>(*snapshot_);
    if (const auto it = next->find(tenant_id); it != next->end())
        next->erase(it);
    if (const auto pv = put_versions_.find(tenant_id); pv != put_versions_.end())
        put_versions_.erase(pv);
    snapshot_ = std::move(next);
    version_.fetch_add(1, std::memory_order_release);
}

auto tenant_capsule_store::find(std::string_view tenant_id) const
    -> std::shared_ptr<const tenant_capsule>
{
    // Lock-free steady-state read via thread-local versioned immutable COW snapshot.
    struct tls_cache_entry
    {
        const tenant_capsule_store* store{nullptr};
        std::uint64_t version{0};
        std::shared_ptr<const snapshot_map> snapshot;
    };
    thread_local tls_cache_entry tls{};

    const auto current_ver = version_.load(std::memory_order_acquire);
    if (tls.store != this || tls.version != current_ver || !tls.snapshot)
    {
        tls.snapshot = load_snapshot();
        tls.store = this;
        tls.version = current_ver;
    }

    const auto it = tls.snapshot->find(tenant_id);
    return it != tls.snapshot->end() ? it->second : nullptr;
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
