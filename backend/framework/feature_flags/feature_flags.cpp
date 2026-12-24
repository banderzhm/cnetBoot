module cnetboot.framework.feature_flags;

import std;

namespace cnetboot::framework::feature_flags {

auto compute_rollout_bucket(
    std::string_view flag_key, std::string_view subject) noexcept -> int
{
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&](std::string_view sv) noexcept
    {
        for (const unsigned char ch : sv)
        {
            hash ^= ch;
            hash *= 1099511628211ULL;
        }
    };
    mix(flag_key);
    mix(":");
    mix(subject);
    return static_cast<int>(hash % 100ULL);
}

void feature_flag_service::upsert(feature_flag_rule rule)
{
    std::unique_lock guard{mutex_};
    auto key = rule.key;
    rules_.insert_or_assign(std::move(key), std::move(rule));
}

void feature_flag_service::reload(std::vector<feature_flag_rule> rules)
{
    std::unordered_map<std::string, feature_flag_rule> next;
    next.reserve(rules.size());
    for (auto& rule : rules)
    {
        auto key = rule.key;
        next.insert_or_assign(std::move(key), std::move(rule));
    }
    std::unique_lock guard{mutex_};
    rules_ = std::move(next);
}

void feature_flag_service::remove(std::string_view key)
{
    std::unique_lock guard{mutex_};
    rules_.erase(std::string{key});
}

auto feature_flag_service::is_enabled(
    std::string_view key, const flag_evaluation_context& context) const -> bool
{
    std::shared_lock guard{mutex_};
    const auto it = rules_.find(std::string{key});
    if (it == rules_.end())
        return false;
    const auto& rule = it->second;
    if (!rule.enabled)
        return false;

    if (!context.user_id.empty() &&
        rule.user_allowlist.contains(std::string{context.user_id}))
        return true;
    if (!context.tenant_id.empty() &&
        rule.tenant_allowlist.contains(std::string{context.tenant_id}))
        return true;

    if (rule.rollout_percentage <= 0)
        return false;
    if (rule.rollout_percentage >= 100)
        return true;

    const auto subject = !context.user_id.empty()
        ? context.user_id
        : context.tenant_id;
    return compute_rollout_bucket(key, subject) < rule.rollout_percentage;
}

auto feature_flag_service::snapshot() const -> std::vector<feature_flag_rule>
{
    std::shared_lock guard{mutex_};
    std::vector<feature_flag_rule> out;
    out.reserve(rules_.size());
    for (const auto& [_, rule] : rules_)
        out.push_back(rule);
    std::ranges::sort(out, {}, &feature_flag_rule::key);
    return out;
}

} // namespace cnetboot::framework::feature_flags
