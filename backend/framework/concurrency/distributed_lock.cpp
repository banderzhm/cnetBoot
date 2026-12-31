module cnetboot.framework.concurrency.distributed_lock;

import std;
import cnetmod.io.io_context;
import cnetmod.coro;
import cnetmod.security.jwt;
import cnetmod.coro.task;
import cnetmod.protocol.redis;

namespace cnetboot::framework::concurrency {
namespace {

constexpr std::string_view acquire_lock_script =
    "if redis.call('SET',KEYS[1],ARGV[1],'NX','PX',ARGV[2]) then return 1 else return 0 end";

constexpr std::string_view release_lock_script =
    "if redis.call('GET',KEYS[1])==ARGV[1] then return redis.call('DEL',KEYS[1]) else return 0 end";

constexpr std::string_view extend_lock_script =
    "if redis.call('GET',KEYS[1])==ARGV[1] then return redis.call('PEXPIRE',KEYS[1],ARGV[2]) else return 0 end";

} // namespace

auto in_memory_lock_store::try_acquire(
    std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    const auto k = std::string{key};
    if (const auto it = entries_.find(k); it != entries_.end())
    {
        if (it->second.expires_at > now)
            co_return false;
        entries_.erase(it);
    }
    entries_.emplace(k, entry{.token = std::string{token}, .expires_at = now + ttl});
    co_return true;
}

auto in_memory_lock_store::release(std::string_view key, std::string_view token)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    std::scoped_lock guard{mutex_};
    const auto it = entries_.find(std::string{key});
    if (it == entries_.end() || it->second.token != token)
        co_return false;
    const bool owned = it->second.expires_at > std::chrono::steady_clock::now();
    entries_.erase(it);
    co_return owned;
}

auto in_memory_lock_store::extend(
    std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock guard{mutex_};
    const auto it = entries_.find(std::string{key});
    if (it == entries_.end() || it->second.token != token || it->second.expires_at <= now)
        co_return false;
    it->second.expires_at = now + ttl;
    co_return true;
}

redis_lock_store::redis_lock_store(cnetmod::redis::redis_template& redis) noexcept
    : redis_{&redis}
{
}

auto redis_lock_store::try_acquire(
    std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    const auto ttl_ms = std::to_string(std::max<std::int64_t>(1, ttl.count()));
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 2> args{std::string{token}, ttl_ms};
    const auto res = co_await redis_->eval_integer(acquire_lock_script, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};
    co_return *res == 1;
}

auto redis_lock_store::release(std::string_view key, std::string_view token)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 1> args{std::string{token}};
    const auto res = co_await redis_->eval_integer(release_lock_script, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};
    co_return *res == 1;
}

auto redis_lock_store::extend(
    std::string_view key, std::string_view token, std::chrono::milliseconds ttl)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    const auto ttl_ms = std::to_string(std::max<std::int64_t>(1, ttl.count()));
    const std::array<std::string, 1> keys{std::string{key}};
    const std::array<std::string, 2> args{std::string{token}, ttl_ms};
    const auto res = co_await redis_->eval_integer(extend_lock_script, keys, args);
    if (!res)
        co_return std::unexpected{res.error().message()};
    co_return *res == 1;
}

lock_lease::lock_lease(lock_store& store, std::string key, std::string token) noexcept
    : store_{&store}, key_{std::move(key)}, token_{std::move(token)}, active_{true}
{
}

lock_lease::lock_lease(lock_lease&& other) noexcept
    : store_{std::exchange(other.store_, nullptr)},
      key_{std::move(other.key_)},
      token_{std::move(other.token_)},
      active_{std::exchange(other.active_, false)}
{
}

auto lock_lease::operator=(lock_lease&& other) noexcept -> lock_lease&
{
    if (this != &other)
    {
        store_ = std::exchange(other.store_, nullptr);
        key_ = std::move(other.key_);
        token_ = std::move(other.token_);
        active_ = std::exchange(other.active_, false);
    }
    return *this;
}

auto lock_lease::active() const noexcept -> bool { return active_; }
auto lock_lease::key() const noexcept -> std::string_view { return key_; }
auto lock_lease::token() const noexcept -> std::string_view { return token_; }

auto lock_lease::extend(std::chrono::milliseconds ttl)
    -> cnetmod::task<std::expected<bool, std::string>>
{
    if (!active_ || store_ == nullptr)
        co_return false;
    co_return co_await store_->extend(key_, token_, ttl);
}

auto lock_lease::release()
    -> cnetmod::task<std::expected<bool, std::string>>
{
    if (!active_ || store_ == nullptr)
        co_return false;
    active_ = false;
    co_return co_await store_->release(key_, token_);
}

distributed_lock_manager::distributed_lock_manager(
    std::shared_ptr<lock_store> store) noexcept
    : store_{std::move(store)}
{
}

auto distributed_lock_manager::try_lock(
    std::string_view resource_key, lock_options options)
    -> cnetmod::task<std::expected<std::optional<lock_lease>, std::string>>
{
    if (!store_)
        co_return std::unexpected{"distributed lock store is not configured"};
    if (options.ttl.count() <= 0) co_return std::unexpected{"invalid lock ttl"};
    const auto token = cnetmod::security::generate_secure_token(16);
    const auto key = std::format("cnetboot:lock:{}", resource_key);

    const auto attempts = std::max<std::size_t>(1U, options.max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt)
    {
        if (attempt && options.retry_interval.count() > 0)
        {
            auto* io = cnetmod::io_context::current();
            if (!io) break;
            co_await cnetmod::async_sleep(*io, options.retry_interval);
        }
        const auto acquired = co_await store_->try_acquire(key, token, options.ttl);
        if (!acquired)
            co_return std::unexpected{acquired.error()};
        if (*acquired)
            co_return std::optional<lock_lease>{lock_lease{*store_, key, token}};
    }
    co_return std::optional<lock_lease>{std::nullopt};
}

} // namespace cnetboot::framework::concurrency
