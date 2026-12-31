export module cnetboot.framework.pagination;

import std;

export namespace cnetboot::framework::pagination {

inline constexpr int default_page_size = 20;
inline constexpr int max_page_size = 100;
inline constexpr int max_page_number = 1000;
inline constexpr std::int64_t max_page_offset = 100'000;

struct page_bounds
{
    int max_size{max_page_size};
    int max_page{max_page_number};
    std::int64_t max_offset{max_page_offset};
};

struct page_request
{
    int page{1};
    int page_size{default_page_size};

    [[nodiscard]] constexpr auto offset() const noexcept -> std::int64_t
    {
        return static_cast<std::int64_t>(page > 1 ? page - 1 : 0) *
            static_cast<std::int64_t>(page_size > 0 ? page_size : 0);
    }
};

/// Sanitized pagination + whitelisted filter parameters passed to a resource_store.
struct resource_query
{
    page_request page{};
    std::map<std::string, std::string, std::less<>> filters{};
};

template <typename T> struct page_result
{
    std::vector<T> items;
    std::int64_t total{};
    int page{1};
    int page_size{default_page_size};
};

/// Clamps page/page_size/offset into safe database bounds (prevents deep-offset table scans).
[[nodiscard]] inline auto normalize(const page_request& request,
    page_bounds bounds = {}) noexcept -> page_request
{
    page_request normalized = request;
    if (normalized.page < 1)
        normalized.page = 1;
    if (normalized.page_size < 1)
        normalized.page_size = default_page_size;
    if (bounds.max_size > 0 && normalized.page_size > bounds.max_size)
        normalized.page_size = bounds.max_size;
    if (bounds.max_page > 0 && normalized.page > bounds.max_page)
        normalized.page = bounds.max_page;
    if (bounds.max_offset > 0 && normalized.offset() > bounds.max_offset)
    {
        const auto max_allowed_page =
            static_cast<int>(bounds.max_offset / normalized.page_size) + 1;
        normalized.page = std::max(1, max_allowed_page);
    }
    return normalized;
}

/// Strictly validates pagination bounds and rejects oversized page/page_size/offset requests.
[[nodiscard]] inline auto validate(const page_request& request,
    page_bounds bounds = {}) -> std::expected<page_request, std::string>
{
    if (request.page < 1)
        return std::unexpected{"page must be >= 1"};
    if (request.page_size < 1)
        return std::unexpected{"page_size must be >= 1"};
    if (bounds.max_size > 0 && request.page_size > bounds.max_size)
        return std::unexpected{std::format("page_size exceeds maximum {}", bounds.max_size)};
    if (bounds.max_page > 0 && request.page > bounds.max_page)
        return std::unexpected{std::format("page exceeds maximum {}", bounds.max_page)};
    if (bounds.max_offset > 0 && request.offset() > bounds.max_offset)
        return std::unexpected{std::format("pagination offset exceeds maximum {}", bounds.max_offset)};
    return request;
}

} // namespace cnetboot::framework::pagination
