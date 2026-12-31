/**
 * @brief Defense-in-depth filesystem and object-key path confinement guard.
 *
 * Defeats directory traversal (`..`, `%2e%2e`), backslash/drive/ADS injection,
 * CRLF/NUL/header injection, Windows reserved device names, sibling-prefix
 * bypass (`/root/t1` vs `/root/t10`), and symlink escape attacks.
 */
export module cnetboot.framework.storage.path_guard;

import std;
import cnetboot.framework.error;

export namespace cnetboot::framework::storage {

inline constexpr std::size_t max_object_key_length{512};
inline constexpr std::size_t max_object_key_depth{16};

namespace detail {

[[nodiscard]] inline auto is_windows_reserved_stem(std::string_view segment) noexcept -> bool
{
    if (const auto dot = segment.find('.'); dot != std::string_view::npos)
        segment = segment.substr(0, dot);
    if (segment.empty() || segment.size() > 4)
        return false;

    std::string upper;
    upper.reserve(segment.size());
    for (const char ch : segment)
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));

    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL")
        return true;
    if (upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) && upper[3] >= '1' &&
        upper[3] <= '9')
        return true;
    return false;
}

[[nodiscard]] inline auto is_strict_subpath(
    const std::filesystem::path& base,
    const std::filesystem::path& candidate) -> bool
{
    auto b = base.generic_string();
    const auto c = candidate.generic_string();
    if (b.empty() || c.size() <= b.size())
        return false;
    if (b.back() != '/')
        b.push_back('/');
    return c.size() > b.size() && c.starts_with(b);
}

} // namespace detail

/// Validates a single tenant directory segment: `[A-Za-z0-9_-]`, 1..64 bytes.
[[nodiscard]] inline auto is_safe_tenant_segment(std::string_view tenant_id) noexcept -> bool
{
    if (tenant_id.empty() || tenant_id.size() > 64)
        return false;
    for (const char ch : tenant_id)
    {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '_' || ch == '-';
        if (!ok)
            return false;
    }
    return true;
}

/// Validates an object storage key using a strict ASCII whitelist `[A-Za-z0-9._/-]`.
/// Rejects `..`, `.`, empty segments (`//`), leading/trailing `/`, `%`, `\`, `:`,
/// NUL, CRLF, control chars, excessive depth, and Windows reserved device names.
[[nodiscard]] inline auto is_safe_object_key(std::string_view key) noexcept -> bool
{
    if (key.empty() || key.size() > max_object_key_length)
        return false;
    if (key.front() == '/' || key.back() == '/')
        return false;

    std::size_t depth = 0;
    std::size_t seg_start = 0;
    for (std::size_t i = 0; i <= key.size(); ++i)
    {
        if (i < key.size())
        {
            const char ch = key[i];
            const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-' || ch == '/';
            if (!allowed)
                return false;
        }
        if (i == key.size() || key[i] == '/')
        {
            const auto seg = key.substr(seg_start, i - seg_start);
            if (seg.empty() || seg == "." || seg == ".." || seg.contains(".."))
                return false;
            if (detail::is_windows_reserved_stem(seg))
                return false;
            if (++depth > max_object_key_depth)
                return false;
            seg_start = i + 1;
        }
    }
    return true;
}

/**
 * @brief Resolves `root_dir / tenant_id / key` with full canonical confinement
 *        and symlink escape rejection.
 */
[[nodiscard]] inline auto resolve_confined_path(
    const std::filesystem::path& root_dir,
    std::string_view tenant_id,
    std::string_view key) -> std::expected<std::filesystem::path, cnetboot::framework::error::error_code>
{
    using error_code = cnetboot::framework::error::error_code;

    if (!is_safe_tenant_segment(tenant_id) || !is_safe_object_key(key))
        return std::unexpected{error_code::request_invalid_argument};

    std::error_code ec;
    const auto canonical_root = std::filesystem::weakly_canonical(root_dir, ec);
    if (ec || canonical_root.empty())
        return std::unexpected{error_code::system_internal_error};

    const auto tenant_root = std::filesystem::weakly_canonical(canonical_root / std::string{tenant_id}, ec);
    if (ec || !detail::is_strict_subpath(canonical_root, tenant_root))
        return std::unexpected{error_code::auth_forbidden};

    // Walk every existing component from tenant_root down to target and reject symlinks.
    std::filesystem::path walk = tenant_root;
    if (std::filesystem::symlink_status(walk, ec).type() == std::filesystem::file_type::symlink)
        return std::unexpected{error_code::auth_forbidden};

    std::size_t seg_start = 0;
    for (std::size_t i = 0; i <= key.size(); ++i)
    {
        if (i == key.size() || key[i] == '/')
        {
            walk /= std::string{key.substr(seg_start, i - seg_start)};
            ec.clear();
            const auto st = std::filesystem::symlink_status(walk, ec);
            if (!ec && st.type() == std::filesystem::file_type::symlink)
                return std::unexpected{error_code::auth_forbidden};
            seg_start = i + 1;
        }
    }

    ec.clear();
    const auto final_path = std::filesystem::weakly_canonical(walk, ec);
    if (ec || !detail::is_strict_subpath(tenant_root, final_path))
        return std::unexpected{error_code::auth_forbidden};

    return final_path;
}

} // namespace cnetboot::framework::storage
