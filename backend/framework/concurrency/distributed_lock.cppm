/**
 * @brief Distributed lock with fencing tokens and CAS lease release/renewal.
 */
export module cnetboot.framework.concurrency.distributed_lock;

import std;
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
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto release(
        std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto extend(
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;
};

class in_memory_lock_store final : public lock_store
{
public:
    [[nodiscard]] auto try_acquire(
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto release(
        std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto extend(
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> override;

private:
    struct entry
    {
        std::string token;
        std::chrono::steady_clock::time_point expires_at;
    };

    std::mutex mutex_;
    std::unordered_map<std::string, entry> entries_;
};

class redis_lock_store final : public lock_store
{
public:
    explicit redis_lock_store(cnetmod::redis::redis_template& redis) noexcept;

    [[nodiscard]] auto try_acquire(
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto release(
        std::string_view key, std::string_view token)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto extend(
        std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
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

    [[nodiscard]] auto release()
        -> cnetmod::task<std::expected<bool, std::string>>;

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

private:
    std::shared_ptr<lock_store> store_;
    std::atomic<std::uint64_t> sequence_{1};
};

} // namespace cnetboot::framework::concurrency
