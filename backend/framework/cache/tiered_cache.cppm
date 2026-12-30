
export module cnetboot.framework.cache.tiered_cache;

import std;
import cnetmod.io.io_context;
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
    template<class Loader>
    auto cached(std::chrono::milliseconds ttl, Loader loader)
    {
        if (ttl.count() <= 0) throw std::invalid_argument("Cache TTL must be positive");
        return [this, ttl, loader = std::move(loader)](saas::tenant_scope scope, std::string key)
            -> cnetmod::task<std::optional<Value>> {
            auto fetch = [&] { return loader(scope, key); };
            co_return co_await get_or_load(scope, key, ttl, fetch);
        };
    }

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
        inflight_.erase(full_key);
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
            if (auto* loop = cnetmod::io_context::current())
                co_await wait_inflight{leader, mutex_, loop};
            else
            {
                // A synchronous caller has no event loop to post back to.
                // Never block the thread that is responsible for loading.
                if (leader->origin == std::this_thread::get_id() && !leader->done.load())
                    throw std::logic_error("Recursive cache load without an event loop");
                leader->done.wait(false, std::memory_order_acquire);
            }
            if (leader->error) std::rethrow_exception(leader->error);
            co_return leader->result;
        }

        std::optional<Value> loaded;
        try { loaded = co_await loader(); }
        catch (...) { leader->error = std::current_exception(); }
        std::vector<continuation> waiters;
        {
            std::scoped_lock lock{mutex_};
            const auto it = inflight_.find(full_key);
            const bool current = it != inflight_.end() && it->second == leader;
            try
            {
                leader->result = loaded;
                if (current && loaded) upsert_locked(full_key, *loaded, clock::now() + ttl);
            }
            catch (...) { leader->error = std::current_exception(); }
            leader->done = true;
            waiters = std::move(leader->waiters);
            if (current) inflight_.erase(it);
        }
        leader->done.notify_all();
        for (auto [loop, handle] : waiters)
            loop->post(handle);
        if (leader->error) std::rethrow_exception(leader->error);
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

    using continuation = std::pair<cnetmod::io_context*, std::coroutine_handle<>>;
    struct inflight_call
    {
        std::optional<Value> result;
        std::exception_ptr error;
        std::thread::id origin = std::this_thread::get_id();
        std::atomic_bool done{false};
        std::vector<continuation> waiters;
    };

    struct wait_inflight
    {
        std::shared_ptr<inflight_call> call;

        std::mutex& mutex;
        cnetmod::io_context* loop;
        auto await_ready() const noexcept -> bool { return false; }
        auto await_suspend(std::coroutine_handle<> h) -> bool
        {
            std::scoped_lock lock{mutex};
            if (call->done) return false;
            call->waiters.emplace_back(loop, h);
            return true;
        }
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
