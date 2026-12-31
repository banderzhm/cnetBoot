export module cnetboot.framework.concurrency.lease_renewal;

import std;
import cnetmod.coro;
import cnetmod.io.io_context;
import cnetmod.executor.async_op;

export namespace cnetboot::framework::concurrency {

// Join the renewal worker before releasing the lease or destroying captures.
template <class Work, class Renew>
auto with_renewal(
    std::chrono::milliseconds ttl,
    Work work,
    Renew renew,
    bool& lost,
    std::stop_source* cancel_work = nullptr) -> cnetmod::task<std::expected<void, std::string>>
{
    auto* io = cnetmod::io_context::current();
    if (!io)
        co_return co_await work();
    cnetmod::cancel_token stop;
    std::expected<void, std::string> result;
    auto worker = [&]() -> cnetmod::task<int> {
        try
        {
            result = co_await work();
        }
        catch (const std::exception& ex)
        {
            result = std::unexpected{std::string{ex.what()}};
        }
        catch (...)
        {
            result = std::unexpected{std::string{"handler exception"}};
        }
        stop.cancel();
        co_return 0;
    };
    auto heartbeat = [&]() -> cnetmod::task<int> {
        try
        {
            while (!stop.is_cancelled())
            {
                auto wait = co_await cnetmod::async_timer_wait(
                    *io,
                    std::max(ttl / 3, std::chrono::milliseconds{1}),
                    stop);
                if (stop.is_cancelled())
                    break;
                if (!wait || !(co_await renew()))
                {
                    lost = true;
                    break;
                }
            }
        }
        catch (...)
        {
            lost = true;
        }
        if (lost && cancel_work)
            cancel_work->request_stop();
        co_return 0;
    };
    (void)co_await cnetmod::when_all(worker(), heartbeat());
    co_return std::move(result);
}
}
