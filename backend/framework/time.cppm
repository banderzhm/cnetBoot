/** @brief UTC formatting helpers shared by transport projections. */
export module cnetboot.framework.time;

import std;

export namespace cnetboot::framework {

[[nodiscard]] auto iso8601_utc(std::int64_t seconds) -> std::string;

[[nodiscard]] auto format_utc_offset(std::int64_t utc_seconds, int offset_hours) -> std::string;

[[nodiscard]] auto now_ms() noexcept -> std::int64_t;

[[nodiscard]] auto now_sec() noexcept -> std::int64_t;

} // namespace cnetboot::framework
