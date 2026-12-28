
export module cnetboot.framework.saas.graceful_drain;

import std;

export namespace cnetboot::framework::saas {


class drain_tracker
{
public:
    class guard
    {
    public:
        guard() noexcept = default;
        explicit guard(drain_tracker* owner) noexcept : owner_{owner} {}
        guard(const guard&) = delete;
        auto operator=(const guard&) -> guard& = delete;

        guard(guard&& other) noexcept
            : owner_{std::exchange(other.owner_, nullptr)}
        {
        }

        auto operator=(guard&& other) noexcept -> guard&
        {
            if (this != &other)
            {
                release();
                owner_ = std::exchange(other.owner_, nullptr);
            }
            return *this;
        }

        ~guard() { release(); }

    private:
        void release() noexcept
        {
            if (owner_ != nullptr)
                owner_->leave();
        }

        drain_tracker* owner_{nullptr};
    };

    [[nodiscard]] auto try_enter() noexcept -> std::optional<guard>
    {
        std::scoped_lock lock{mutex_};
        if (draining_)
            return std::nullopt;
        ++in_flight_;
        return guard{this};
    }

    void begin_drain() noexcept
    {
        std::scoped_lock lock{mutex_};
        draining_ = true;
        if (in_flight_ == 0)
            cv_.notify_all();
    }

    [[nodiscard]] auto draining() const noexcept -> bool
    {
        std::scoped_lock lock{mutex_};
        return draining_;
    }

    [[nodiscard]] auto in_flight() const noexcept -> std::size_t
    {
        std::scoped_lock lock{mutex_};
        return in_flight_;
    }

    [[nodiscard]] auto wait_drained(std::chrono::milliseconds timeout) -> bool
    {
        std::unique_lock lock{mutex_};
        return cv_.wait_for(lock, timeout, [this]() noexcept
        {
            return draining_ && in_flight_ == 0;
        });
    }

private:
    void leave() noexcept
    {
        std::scoped_lock lock{mutex_};
        if (in_flight_ > 0)
            --in_flight_;
        if (draining_ && in_flight_ == 0)
            cv_.notify_all();
    }

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool draining_{false};
    std::size_t in_flight_{0};
};

} // namespace cnetboot::framework::saas
