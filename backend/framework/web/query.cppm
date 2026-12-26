export module cnetboot.framework.web.query;

import std;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

export namespace cnetboot::framework::web::query {


[[nodiscard]] auto value(std::string_view query, std::string_view key) -> std::optional<std::string>;


[[nodiscard]] auto integer(std::string_view query, std::string_view key) -> std::optional<int>;


[[nodiscard]] auto integer_list(std::string_view query, std::string_view key) -> std::optional<std::vector<int>>;

/**
 * @brief Parses an unsigned decimal route identifier.
 *
 * @param raw Route parameter text.
 * @return The positive identifier, or std::nullopt when the text is empty,
 * malformed, zero, or outside the uint64_t range.
 */
[[nodiscard]] auto path_id(std::string_view raw) -> std::optional<std::uint64_t>;

/**
 * @brief Parses and clamps pagination parameters (page + pageSize/page_size)
 *        within safe database bounds.
 */
[[nodiscard]] auto page(std::string_view query,
    cnetboot::framework::pagination::page_bounds bounds = {})
    -> cnetboot::framework::pagination::page_request;

/**
 * @brief Strictly parses and validates pagination parameters, rejecting malformed
 *        or oversized page/pageSize/offset inputs with request_invalid_argument (400).
 */
[[nodiscard]] auto strict_page(std::string_view query,
    cnetboot::framework::pagination::page_bounds bounds = {})
    -> std::expected<cnetboot::framework::pagination::page_request,
        cnetboot::framework::error::error_code>;

} // namespace cnetboot::framework::web::query
