/**
 * @brief Distributed lock with owner tokens and CAS lease release/renewal.
 */
export module cnetboot.framework.concurrency.distributed_lock;

import std;
import cnetmod.coro.mutex;
import cnetboot.framework.error;
import cnetboot.framework.concurrency.lease_renewal;
import cnetmod.coro.task;
import cnetmod.protocol.redis;

export namespace cnetboot::framework::concurrency {

struct lock_options
{
    std::chrono::milliseconds ttl{30000};
    std::chrono::milliseconds retry_interval{50};
    std::size_t max_attempts{1};
};

class lock_store
{
public:
    virtual ~lock_store() = default;

    [[nodiscard]] virtual auto try_acquire(
        std::string_view key,
        std::string_view token,
        std::chrono::milliseconds ttl) -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto release(std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto extend(
        std::string_view key,
        std::string_view token,
        std::chrono::milliseconds ttl) -> cnetmod::task<std::expected<bool, std::string>> = 0;
};

class in_memory_lock_store final : public lock_store
{
public:
    [[nodiscard]] auto try_acquire(
        std::string_view key,
        std::string_view token,
        std::chrono::milliseconds ttl) -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto release(std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto extend(std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> override;

private:
    struct entry
    {
        std::string token;
        std::chrono::steady_clock::time_point expires_at;
    };

    cnetmod::async_mutex mutex_;
    std::unordered_map<std::string, entry> entries_;
};

class redis_lock_store final : public lock_store
{
public:
    explicit redis_lock_store(cnetmod::redis::redis_template& redis) noexcept;

    [[nodiscard]] auto try_acquire(
        std::string_view key,
        std::string_view token,
        std::chrono::milliseconds ttl) -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto release(std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto extend(std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> override;

private:
    cnetmod::redis::redis_template* redis_;
};

class lock_lease
{
public:
    lock_lease() noexcept = default;
    lock_lease(lock_store& store, std::string key, std::string token) noexcept;

    lock_lease(const lock_lease&) = delete;
    auto operator=(const lock_lease&) -> lock_lease& = delete;
    lock_lease(lock_lease&& other) noexcept;
    auto operator=(lock_lease&& other) noexcept -> lock_lease&;

    [[nodiscard]] auto active() const noexcept -> bool;
    [[nodiscard]] auto key() const noexcept -> std::string_view;
    [[nodiscard]] auto token() const noexcept -> std::string_view;

    [[nodiscard]] auto extend(std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>>;

    [[nodiscard]] auto release() -> cnetmod::task<std::expected<bool, std::string>>;

private:
    lock_store* store_{};
    std::string key_;
    std::string token_;
    bool active_{false};
};

class distributed_lock_manager
{
public:
    explicit distributed_lock_manager(std::shared_ptr<lock_store> store) noexcept;

    [[nodiscard]] auto try_lock(std::string_view resource_key, lock_options options = {})
        -> cnetmod::task<std::expected<std::optional<lock_lease>, std::string>>;

    // The callback must observe cancellation before irreversible operations.
    // A lost lease cannot roll back work already sent to an external store.
    template <class T, class Work>
    auto execute(std::string key, Work work, lock_options options = {})
        -> cnetmod::task<std::expected<T, error::error_code>>
    {
        using code = error::error_code;
        std::stop_source stop;
        auto acquired = co_await try_lock(key, options);
        if (!acquired)
            co_return std::unexpected{code::upstream_unavailable};
        if (!*acquired)
            co_return std::unexpected{code::request_idempotency_conflict};
        auto& lease = **acquired;
        bool lost = false;
        std::expected<T, code> result = std::unexpected{code::system_commit_unknown};
        auto run = [&]() -> cnetmod::task<std::expected<void, std::string>> {
            result = co_await work(stop.get_token());
            co_return {};
        };
        auto renew = [&]() -> cnetmod::task<bool> {
            auto ok = co_await lease.extend(options.ttl);
            co_return ok && *ok;
        };
        try
        {
            auto done = co_await with_renewal(options.ttl, run, renew, lost, &stop);
            if (!done)
                lost = true;
        }
        catch (...)
        {
            lost = true;
        }
        try
        {
            auto released = co_await lease.release();
            if (!released || !*released)
                lost = true;
        }
        catch (...)
        {
            lost = true;
        }
        if (lost)
            co_return std::unexpected{code::system_commit_unknown};
        co_return std::move(result);
    }

private:
    std::shared_ptr<lock_store> store_;
};

} // namespace cnetboot::framework::concurrency
