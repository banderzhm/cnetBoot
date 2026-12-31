/**
 * @brief Thread-safe runtime feature flags with tenant/user allowlists and
 *        deterministic percentage rollout bucketing.
 */
export module cnetboot.framework.feature_flags;

import std;
import cnetboot.framework.concurrency.published_state;

export namespace cnetboot::framework::feature_flags {

struct feature_flag_rule
{
    std::string key;
    bool enabled{false};
    int rollout_percentage{0};
    std::unordered_set<std::string> tenant_allowlist;
    std::unordered_set<std::string> user_allowlist;
};

struct flag_evaluation_context
{
    std::string_view tenant_id{"default"};
    std::string_view user_id{};
};

[[nodiscard]] auto compute_rollout_bucket(
    std::string_view flag_key, std::string_view subject) noexcept -> int;

class feature_flag_service
{
public:
    feature_flag_service() = default;

    void upsert(feature_flag_rule rule);
    void reload(std::vector<feature_flag_rule> rules);
    void remove(std::string_view key);

    [[nodiscard]] auto is_enabled(
        std::string_view key,
        const flag_evaluation_context& context = {}) const -> bool;

    [[nodiscard]] auto snapshot() const -> std::vector<feature_flag_rule>;

private:
    cnetboot::framework::concurrency::published_state<std::unordered_map<std::string, feature_flag_rule>> rules_;
};

} // namespace cnetboot::framework::feature_flags
