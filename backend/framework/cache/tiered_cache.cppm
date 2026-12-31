
export module cnetboot.framework.cache.tiered_cache;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.channel;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::cache {

/**
 * @brief Tenant-scoped bounded LRU+TTL cache with singleflight miss coalescing.
 */
template <typename Value>
class tiered_cache
{
public:
    // Declare the loader and TTL once. Call with a tenant scope and a
    // canonical key including any user- or permission-specific dimensions.
    template <class Loader>
    auto cached(std::chrono::milliseconds ttl, Loader loader)
    {
        if (ttl.count() <= 0)
            throw std::invalid_argument("Cache TTL must be positive");
        return [this, ttl, loader = std::move(loader)](
                   saas::tenant_scope scope,
                   std::string key) -> cnetmod::task<std::optional<Value>> {
            auto fetch = [&] {
                return loader(scope, key);
            };
            co_return co_await get_or_load(scope, key, ttl, fetch);
        };
    }

    explicit tiered_cache(std::size_t max_entries = 1024) noexcept
        : max_entries_{std::max<std::size_t>(1, max_entries)}
    {}

    auto put(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        Value value,
        std::chrono::milliseconds ttl) -> cnetmod::task<void>
    {
        const auto full_key = scope.scoped_key(key);
        const auto expires_at = clock::now() + ttl;
        co_await mutex_.lock();
        cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
        inflight_.erase(full_key);
        upsert_locked(full_key, std::move(value), expires_at);
    }

    [[nodiscard]] auto find(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
        -> cnetmod::task<std::optional<Value>>
    {
        const auto full_key = scope.scoped_key(key);
        co_await mutex_.lock();
        cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
        co_return lookup_locked(full_key);
    }

    auto invalidate(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
        -> cnetmod::task<void>
    {
        const auto full_key = scope.scoped_key(key);
        co_await mutex_.lock();
        cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
        inflight_.erase(full_key);
        if (const auto it = index_.find(full_key); it != index_.end())
        {
            lru_.erase(it->second);
            index_.erase(it);
        }
    }

    template <typename Loader>
    [[nodiscard]] auto get_or_load(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::chrono::milliseconds ttl,
        Loader&& loader) -> cnetmod::task<std::optional<Value>>
    {
        const auto full_key = scope.scoped_key(key);
        std::shared_ptr<inflight_call> leader;
        bool is_leader = false;

        {
            co_await mutex_.lock();
            cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
            if (auto cached = lookup_locked(full_key))
                co_return cached;

            if (const auto it = inflight_.find(full_key); it != inflight_.end())
            {
                leader = it->second;
            }
            else
            {
                leader = std::make_shared<inflight_call>();
                inflight_.emplace(full_key, leader);
                is_leader = true;
            }
        }

        if (!is_leader)
        {
            // Closing the channel broadcasts completion, including to late followers.
            (void)co_await leader->ready.receive();
            if (leader->error)
                std::rethrow_exception(leader->error);
            co_return leader->result;
        }

        std::optional<Value> loaded;
        try
        {
            loaded = co_await loader();
        }
        catch (...)
        {
            leader->error = std::current_exception();
        }
        {
            co_await mutex_.lock();
            cnetmod::async_lock_guard access{mutex_, std::adopt_lock};
            const auto it = inflight_.find(full_key);
            const bool current = it != inflight_.end() && it->second == leader;
            try
            {
                leader->result = loaded;
                if (current && loaded)
                    upsert_locked(full_key, *loaded, clock::now() + ttl);
            }
            catch (...)
            {
                leader->error = std::current_exception();
            }
            if (current)
                inflight_.erase(it);
        }
        leader->ready.close();
        if (leader->error)
            std::rethrow_exception(leader->error);
        co_return loaded;
    }

private:
    using clock = std::chrono::steady_clock;

    struct entry
    {
        std::string key;
        Value value;
        clock::time_point expires_at;
    };

    struct inflight_call
    {
        std::optional<Value> result;
        std::exception_ptr error;
        cnetmod::channel<bool> ready{0};
    };

    [[nodiscard]] auto lookup_locked(const std::string& full_key) -> std::optional<Value>
    {
        const auto it = index_.find(full_key);
        if (it == index_.end())
            return std::nullopt;
        if (clock::now() >= it->second->expires_at)
        {
            lru_.erase(it->second);
            index_.erase(it);
            return std::nullopt;
        }
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->value;
    }

    void upsert_locked(const std::string& full_key, Value value, clock::time_point expires_at)
    {
        if (const auto it = index_.find(full_key); it != index_.end())
        {
            it->second->value = std::move(value);
            it->second->expires_at = expires_at;
            lru_.splice(lru_.begin(), lru_, it->second);
            return;
        }
        if (lru_.size() >= max_entries_)
        {
            index_.erase(lru_.back().key);
            lru_.pop_back();
        }
        lru_.push_front(entry{full_key, std::move(value), expires_at});
        index_[lru_.front().key] = lru_.begin();
    }

    std::size_t max_entries_;
    cnetmod::async_mutex mutex_;
    std::list<entry> lru_;
    std::unordered_map<std::string, typename std::list<entry>::iterator> index_;
    std::unordered_map<std::string, std::shared_ptr<inflight_call>> inflight_;
};

} // namespace cnetboot::framework::cache
