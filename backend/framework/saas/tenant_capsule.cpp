
module cnetboot.framework.saas.tenant_capsule;

import std;

namespace cnetboot::framework::saas {

auto tenant_capsule::allows_model(std::string_view model) const noexcept -> bool
{
    if (allowed_models.empty())
        return true;
    return std::ranges::any_of(allowed_models, [model](std::string_view item) noexcept {
        return item == model;
    });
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

tenant_scope::tenant_scope(std::shared_ptr<const tenant_capsule> capsule, bool system_admin) noexcept
    : capsule_{std::move(capsule)},
      system_admin_{system_admin}
{}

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
    : identity_{[] {
          static std::atomic_uint64_t ids{};
          return ++ids;
      }()}
{}

void tenant_capsule_store::put(tenant_capsule capsule)
{
    if (capsule.tenant_id.empty())
        return;
    auto entry = std::make_shared<const tenant_capsule>(std::move(capsule));
    auto before = std::atomic_load(&current_);
    for (;;)
    {
        auto next = std::make_shared<state>(*before);
        next->puts[entry->tenant_id] = ++next->version;
        next->entries[entry->tenant_id] = entry;
        if (std::atomic_compare_exchange_weak(&current_, &before, std::shared_ptr<const state>{next}))
            break;
    }
    epoch_.fetch_add(1, std::memory_order_release);
}

void tenant_capsule_store::replace_all(
    std::vector<tenant_capsule> capsules,
    std::uint64_t expected_base_version)
{
    auto base = std::make_shared<state>();
    for (auto& capsule : capsules)
    {
        if (capsule.tenant_id.empty())
            continue;
        auto entry = std::make_shared<const tenant_capsule>(std::move(capsule));
        base->entries.insert_or_assign(entry->tenant_id, entry);
    }

    auto before = std::atomic_load(&current_);
    for (;;)
    {
        auto next = base;
        if (expected_base_version != before->version && !before->entries.empty())
        {
            next = std::make_shared<state>(*base);
            next->puts = before->puts;
            for (const auto& [id, entry] : before->entries)
            {
                if (auto it = next->entries.find(id); it != next->entries.end())
                {
                    if (entry->version > it->second->version)
                        it->second = entry;
                }
                else if (auto put = before->puts.find(id); expected_base_version &&
                    put != before->puts.end() && put->second > expected_base_version)
                    next->entries.emplace(id, entry);
                else
                    next->puts.erase(id);
            }
        }
        next->version = before->version + 1;
        if (std::atomic_compare_exchange_strong(&current_, &before, std::shared_ptr<const state>{next}))
            break;
    }
    epoch_.fetch_add(1, std::memory_order_release);
}

void tenant_capsule_store::invalidate(std::string_view tenant_id)
{
    auto before = std::atomic_load(&current_);
    while (before->entries.contains(tenant_id))
    {
        auto next = std::make_shared<state>(*before);
        next->entries.erase(next->entries.find(tenant_id));
        next->puts.erase(std::string{tenant_id});
        ++next->version;
        if (std::atomic_compare_exchange_weak(&current_, &before, std::shared_ptr<const state>{next}))
        {
            epoch_.fetch_add(1, std::memory_order_release);
            return;
        }
    }
}

auto tenant_capsule_store::find(std::string_view tenant_id) const -> std::shared_ptr<const tenant_capsule>
{
    // Lock-free steady-state read via thread-local versioned immutable COW snapshot.
    struct tls_cache_entry
    {
        std::uint64_t store{};
        std::uint64_t version{0};
        std::shared_ptr<const state> snapshot;
    };
    thread_local tls_cache_entry tls{};

    const auto current_ver = epoch_.load(std::memory_order_acquire);
    if (tls.store != identity_ || tls.version != current_ver || !tls.snapshot)
    {
        tls.snapshot = std::atomic_load(&current_);
        tls.store = identity_;
        tls.version = current_ver;
    }

    const auto it = tls.snapshot->entries.find(tenant_id);
    return it != tls.snapshot->entries.end() ? it->second : nullptr;
}

auto tenant_scope_issuer::issue(std::shared_ptr<const tenant_capsule> capsule)
    -> std::optional<tenant_scope>
{
    if (!capsule || capsule->tenant_id.empty())
        return std::nullopt;
    return tenant_scope{std::move(capsule), false};
}

auto tenant_scope_issuer::issue_from_store(const tenant_capsule_store& store, std::string_view tenant_id)
    -> std::optional<tenant_scope>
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
