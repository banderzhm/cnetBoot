
export module cnetboot.framework.saas.tenant_capsule;

import std;

export namespace cnetboot::framework::saas {


struct tenant_capsule
{
    std::string tenant_id;
    std::string plan{"free"};
    std::uint64_t version{1};
    std::vector<std::string> allowed_models; ///< Empty allows all configured models.
    bool allow_thinking{true};
    bool allow_fast_mode{false};
    int max_thinking_budget{0};              ///< 0 means unlimited.
    std::uint32_t max_concurrent_streams{4};
    bool gas_exempt{false};                  ///< True for BYOK tenants billed externally.
    std::string byok_provider;               ///< Optional tenant-owned provider override.
    std::set<std::string, std::less<>> features;

    [[nodiscard]] auto allows_model(std::string_view model) const noexcept -> bool;
    [[nodiscard]] auto allows_feature(std::string_view flag) const noexcept -> bool;
    [[nodiscard]] auto clamp_thinking_budget(int requested) const noexcept -> int;
};


class tenant_scope_issuer;


/**
 * @brief Unforgeable capability token granting tenant-scoped access.
 *
 * Business mappers, caches, storage adapters, and AI services accept this token
 * instead of raw strings so cross-tenant isolation is enforced by the type system.
 */
class tenant_scope
{
public:
    [[nodiscard]] auto tenant_id() const noexcept -> std::string_view;
    [[nodiscard]] auto capsule() const noexcept -> const tenant_capsule&;
    [[nodiscard]] auto is_system_admin() const noexcept -> bool;
    [[nodiscard]] auto scoped_key(std::string_view key) const -> std::string;

private:
    friend class tenant_scope_issuer;

    tenant_scope(std::shared_ptr<const tenant_capsule> capsule, bool system_admin) noexcept;

    std::shared_ptr<const tenant_capsule> capsule_;
    bool system_admin_{false};
};


class tenant_capsule_store
{
public:
    tenant_capsule_store();

    void put(tenant_capsule capsule);
    /// Batch snapshot publication: builds the full immutable map outside the write lock.
    /// When expected_base_version matches the current store version (the uncontended 99.9%
    /// fast path), publishes in O(1) with zero map traversal under lock. When concurrent
    /// put() calls occurred since expected_base_version, merges newer versions AND preserves
    /// newly created tenants inserted after expected_base_version.
    void replace_all(std::vector<tenant_capsule> capsules,
        std::uint64_t expected_base_version = 0);
    void invalidate(std::string_view tenant_id);

    [[nodiscard]] auto find(std::string_view tenant_id) const
        -> std::shared_ptr<const tenant_capsule>;

    [[nodiscard]] auto snapshot_version() const noexcept -> std::uint64_t
    {
        return version_.load(std::memory_order_acquire);
    }

private:
    using snapshot_map =
        std::map<std::string, std::shared_ptr<const tenant_capsule>, std::less<>>;

    [[nodiscard]] auto load_snapshot() const -> std::shared_ptr<const snapshot_map>;

    mutable std::mutex write_mutex_;
    std::shared_ptr<const snapshot_map> snapshot_;
    std::map<std::string, std::uint64_t, std::less<>> put_versions_;
    std::atomic<std::uint64_t> version_{1};
};


class tenant_scope_issuer
{
public:
    [[nodiscard]] static auto issue(std::shared_ptr<const tenant_capsule> capsule)
        -> std::optional<tenant_scope>;

    [[nodiscard]] static auto issue_from_store(const tenant_capsule_store& store,
        std::string_view tenant_id) -> std::optional<tenant_scope>;

    [[nodiscard]] static auto issue_system_admin(std::string actor_id) -> tenant_scope;
};

} // namespace cnetboot::framework::saas
