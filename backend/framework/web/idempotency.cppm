/**
 * @brief HTTP Idempotency-Key middleware with in-progress conflict detection
 *        and completed response replay.
 */
export module cnetboot.framework.web.idempotency;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.redis;

export namespace cnetboot::framework::web {

struct idempotent_policy
{
    std::int64_t ttl_seconds{86400};
    bool required{false};
};

/// Automatic payload-fingerprint anti-duplicate submission policy (no client key needed).
/// Blocks accidental double-clicks and concurrent re-entry with identical payload within
/// `window_seconds` by returning 409 REQUEST.IDEMPOTENCY_CONFLICT.
struct repeat_submit_policy
{
    std::int64_t window_seconds{5};
};

struct idempotency_options
{
    bool enabled{true};
    std::string header_name{"Idempotency-Key"};
    std::int64_t in_progress_ttl_seconds{60};
    std::int64_t completed_ttl_seconds{86400};
    std::size_t max_key_length{128};
    std::vector<std::string> trusted_proxies{};
};

struct cached_idempotent_response
{
    int status_code{200};
    std::string content_type{"application/json"};
    std::string body;
};

enum class idempotency_claim_state
{
    acquired,
    in_progress,
    completed,
};

struct idempotency_claim_result
{
    idempotency_claim_state state{idempotency_claim_state::acquired};
    std::optional<cached_idempotent_response> replay;
};

class idempotency_store
{
public:
    virtual ~idempotency_store() = default;

    [[nodiscard]] virtual auto claim(
        std::string_view key, std::chrono::seconds in_progress_ttl)
        -> cnetmod::task<std::expected<idempotency_claim_result, std::string>> = 0;

    [[nodiscard]] virtual auto complete(
        std::string_view key,
        const cached_idempotent_response& response,
        std::chrono::seconds completed_ttl)
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto abandon(std::string_view key)
        -> cnetmod::task<void> = 0;
};

class in_memory_idempotency_store final : public idempotency_store
{
public:
    [[nodiscard]] auto claim(
        std::string_view key, std::chrono::seconds in_progress_ttl)
        -> cnetmod::task<std::expected<idempotency_claim_result, std::string>> override;

    [[nodiscard]] auto complete(
        std::string_view key,
        const cached_idempotent_response& response,
        std::chrono::seconds completed_ttl)
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto abandon(std::string_view key)
        -> cnetmod::task<void> override;

private:
    struct record
    {
        bool completed{false};
        cached_idempotent_response response;
        std::chrono::steady_clock::time_point expires_at;
    };

    std::mutex mutex_;
    std::unordered_map<std::string, record> records_;
};

class redis_idempotency_store final : public idempotency_store
{
public:
    explicit redis_idempotency_store(cnetmod::redis::redis_template& redis) noexcept;

    [[nodiscard]] auto claim(
        std::string_view key, std::chrono::seconds in_progress_ttl)
        -> cnetmod::task<std::expected<idempotency_claim_result, std::string>> override;

    [[nodiscard]] auto complete(
        std::string_view key,
        const cached_idempotent_response& response,
        std::chrono::seconds completed_ttl)
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto abandon(std::string_view key)
        -> cnetmod::task<void> override;

private:
    cnetmod::redis::redis_template* redis_;
};

[[nodiscard]] auto with_idempotency(
    cnetmod::http::endpoint_metadata metadata,
    std::int64_t ttl_seconds = 86400,
    bool required = false) -> cnetmod::http::endpoint_metadata;

[[nodiscard]] auto with_repeat_submit(
    cnetmod::http::endpoint_metadata metadata,
    std::int64_t window_seconds = 5) -> cnetmod::http::endpoint_metadata;

[[nodiscard]] auto idempotency_middleware(
    std::shared_ptr<idempotency_store> store,
    idempotency_options options = {}) -> cnetmod::http::middleware_fn;

} // namespace cnetboot::framework::web
