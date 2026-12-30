/**
 * @brief Redis-backed distributed adapters for HTTP idempotency and rate limiting.
 *        Kept separate from framework_web so pure-HTTP apps do not link Redis.
 */
export module cnetboot.framework.web.redis_stores;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.redis;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.rate_limit;

export namespace cnetboot::framework::web {

class redis_idempotency_store final : public idempotency_store
{
public:
    explicit redis_idempotency_store(cnetmod::redis::redis_template& redis) noexcept;

    [[nodiscard]] auto claim(
        std::string_view key, std::chrono::seconds in_progress_ttl)
        -> cnetmod::task<std::expected<idempotency_claim_result, std::string>> override;

    [[nodiscard]] auto complete(
        std::string_view key,
        std::string_view owner, const cached_idempotent_response& response,
        std::chrono::seconds completed_ttl)
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto renew(std::string_view key, std::string_view owner, std::chrono::seconds ttl)
        -> cnetmod::task<bool> override;

    [[nodiscard]] auto abandon(std::string_view key, std::string_view owner)
        -> cnetmod::task<void> override;

private:
    cnetmod::redis::redis_template* redis_;
};

class redis_rate_limit_store final : public distributed_rate_limit_store
{
public:
    explicit redis_rate_limit_store(cnetmod::redis::redis_template& redis) noexcept;

    [[nodiscard]] auto allow(
        std::string_view key, double rate_per_second, double burst)
        -> cnetmod::task<std::expected<rate_limit_decision, std::string>> override;

private:
    cnetmod::redis::redis_template* redis_;
};

} // namespace cnetboot::framework::web
