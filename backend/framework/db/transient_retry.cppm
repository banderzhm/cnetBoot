/**
 * @brief Transient network/deadlock retry helper for idempotent MySQL and
 *        PostgreSQL operations (read queries, upserts, outbox/config polling).
 *
 * Non-idempotent writes must NEVER use this helper; only callers that guarantee
 * idempotency should opt in.
 */
export module cnetboot.framework.db.transient_retry;

import std;
import cnetmod.coro.task;
import cnetmod.coro.timer;
import cnetmod.io.io_context;

export namespace cnetboot::framework::db {

struct db_retry_policy
{
    int max_attempts{3};
    std::chrono::milliseconds base_delay{100};
};

/// Returns true when the error message indicates a transient transport or
/// concurrency failure across MySQL (2006/2013/1213/1205) or PostgreSQL
/// (08003/08006/40001/40P01/57P01), safe to retry for idempotent operations.
[[nodiscard]] inline auto is_transient_db_error(std::string_view message) noexcept -> bool
{
    if (message.empty())
        return false;

    std::string lower;
    lower.reserve(message.size());
    for (const char ch : message)
    {
        lower.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }

    constexpr std::array<std::string_view, 19> patterns{
        "gone away",
        "lost connection",
        "2006",
        "2013",
        "1213",
        "1205",
        "deadlock",
        "lock wait timeout",
        "40001",
        "40p01",
        "57p01",
        "08006",
        "08003",
        "connection reset",
        "broken pipe",
        "connection closed",
        "not connected",
        "timed out",
        "eof",
    };

    for (const auto p : patterns)
    {
        if (lower.find(p) != std::string::npos)
            return true;
    }
    return false;
}

/// Executes an idempotent database coroutine with bounded exponential backoff
/// ONLY on transient transport/deadlock errors. Non-transient errors (e.g.
/// constraint violations, syntax errors) fail fast on the first attempt.
template <typename OpFn>
[[nodiscard]] auto retry_idempotent_db(OpFn&& op, db_retry_policy policy = {},
    cnetmod::io_context* io = nullptr)
    -> decltype(op())
{
    const int attempts = std::max(1, policy.max_attempts);
    auto* active_io = io ? io : cnetmod::io_context::current();

    for (int attempt = 0; attempt < attempts; ++attempt)
    {
        auto res = co_await op();
        if (res || attempt + 1 >= attempts || !is_transient_db_error(res.error()))
            co_return res;
        if (active_io != nullptr)
        {
            const auto delay = policy.base_delay * (1 << std::min(attempt, 4));
            co_await cnetmod::async_sleep(*active_io, delay);
        }
    }
    co_return co_await op();
}

} // namespace cnetboot::framework::db
