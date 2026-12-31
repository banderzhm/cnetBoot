
export module cnetboot.framework.saas.graceful_drain;

import std;
import cnetmod.coro.task;
import cnetmod.coro.cancel;
import cnetmod.io.io_context;
import cnetmod.executor.async_op;

export namespace cnetboot::framework::saas {

class drain_tracker
{
public:
    class guard
    {
    public:
        guard() noexcept = default;

        guard(const guard&) = delete;
        auto operator=(const guard&) -> guard& = delete;

        guard(guard&& other) noexcept
            : owner_{std::exchange(other.owner_, nullptr)}
        {}

        auto operator=(guard&& other) noexcept -> guard&
        {
            if (this != &other)
            {
                release();
                owner_ = std::exchange(other.owner_, nullptr);
            }
            return *this;
        }

        ~guard()
        {
            release();
        }

    private:
        friend class drain_tracker;
        explicit guard(drain_tracker* owner) noexcept
            : owner_{owner}
        {}
        void release() noexcept
        {
            if (owner_ != nullptr)
                owner_->leave();
        }

        drain_tracker* owner_{nullptr};
    };

    [[nodiscard]] auto try_enter() noexcept -> std::optional<guard>
    {
        auto value = state_.load();
        while (value < closing - 1)
        {
            if (state_.compare_exchange_weak(value, value + 1))
                return guard{this};
        }
        return std::nullopt;
    }

    void begin_drain() noexcept
    {
        if (state_.fetch_or(closing) == 0)
            drained_.request_stop();
    }

    [[nodiscard]] auto draining() const noexcept -> bool
    {
        return (state_.load() & closing) != 0;
    }
    [[nodiscard]] auto in_flight() const noexcept -> std::size_t
    {
        return state_.load() & (closing - 1);
    }

    [[nodiscard]] auto wait_drained(std::chrono::milliseconds timeout) -> cnetmod::task<bool>
    {
        if (state_.load() == closing)
            co_return true;
        if (timeout.count() <= 0)
            co_return false;
        auto* io = cnetmod::io_context::current();
        if (!io)
            throw std::logic_error("Waiting for active requests requires a running io_context");
        cnetmod::cancel_token token;
        std::stop_callback done{drained_.get_token(), [&token]() noexcept { token.cancel(); }};
        if (!token.is_cancelled())
            (void)co_await cnetmod::async_timer_wait(*io, timeout, token);
        co_return state_.load() == closing;
    }

private:
    void leave() noexcept
    {
        if (state_.fetch_sub(1) == closing + 1)
            drained_.request_stop();
    }

    // Admission and closure share one atomic transition. A late entrant cannot
    // increment the count after shutdown observes zero.
    static constexpr std::size_t closing = std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);
    std::atomic_size_t state_{};
    std::stop_source drained_;
};

} // namespace cnetboot::framework::saas
