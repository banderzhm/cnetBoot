export module cnetboot.framework.security.current_user;

import std;

export namespace cnetboot::security {

/**
 * @brief Immutable authenticated identity propagated through one request.
 */
struct current_user
{
    std::int64_t id{};
    std::int64_t department_id{};
    std::string tenant_id;
    std::string union_id;
    std::string username;
    bool entitlement_exempt{};
    std::vector<std::string> roles;
    std::vector<std::string> permissions;
    std::unordered_map<std::string, std::string> extra_ids;

    [[nodiscard]] auto find_extra_id(std::string_view key) const -> std::optional<std::string_view>
    {
        if (const auto it = extra_ids.find(std::string{key}); it != extra_ids.end())
            return std::string_view{it->second};
        return std::nullopt;
    }
};

[[nodiscard]] inline auto should_consume_entitlement(const current_user& user) noexcept -> bool
{
    return !user.entitlement_exempt;
}

} // namespace cnetboot::security
