
export module cnetboot.framework.cache.tiered_cache;

import std;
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
    explicit tiered_cache(std::size_t max_entries = 1024) noexcept
        : max_entries_{std::max<std::size_t>(1, max_entries)}
    {
    }

    void put(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key, Value value, std::chrono::milliseconds ttl)
    {
        const auto full_key = scope.scoped_key(key);
        const auto expires_at = clock::now() + ttl;
        std::scoped_lock lock{mutex_};
        upsert_locked(full_key, std::move(value), expires_at);
    }

    [[nodiscard]] auto find(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key) -> std::optional<Value>
    {
        const auto full_key = scope.scoped_key(key);
        std::scoped_lock lock{mutex_};
        return lookup_locked(full_key);
    }

    void invalidate(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
    {
        const auto full_key = scope.scoped_key(key);
        std::scoped_lock lock{mutex_};
        if (const auto it = index_.find(full_key); it != index_.end())
        {
            lru_.erase(it->second);
            index_.erase(it);
        }
    }

    template <typename Loader>
    [[nodiscard]] auto get_or_load(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key, std::chrono::milliseconds ttl, Loader&& loader)
        -> cnetmod::task<std::optional<Value>>
    {
        const auto full_key = scope.scoped_key(key);
        std::shared_ptr<inflight_call> leader;
        bool is_leader = false;

        {
            std::scoped_lock lock{mutex_};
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
            co_await wait_inflight{leader};
            co_return leader->result;
        }

        auto loaded = co_await loader();
        std::vector<std::coroutine_handle<>> waiters;
        {
            std::scoped_lock lock{mutex_};
            if (loaded)
                upsert_locked(full_key, *loaded, clock::now() + ttl);
            leader->result = loaded;
            leader->done = true;
            waiters = std::move(leader->waiters);
            inflight_.erase(full_key);
        }
        for (auto h : waiters)
            if (h)
                h.resume();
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
        bool done{false};
        std::vector<std::coroutine_handle<>> waiters;
    };

    struct wait_inflight
    {
        std::shared_ptr<inflight_call> call;

        auto await_ready() const noexcept -> bool { return call->done; }
        void await_suspend(std::coroutine_handle<> h) { call->waiters.push_back(h); }
        void await_resume() const noexcept {}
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

    void upsert_locked(const std::string& full_key, Value value,
        clock::time_point expires_at)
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
    std::mutex mutex_;
    std::list<entry> lru_;
    std::unordered_map<std::string, typename std::list<entry>::iterator> index_;
    std::unordered_map<std::string, std::shared_ptr<inflight_call>> inflight_;
};

} // namespace cnetboot::framework::cache
