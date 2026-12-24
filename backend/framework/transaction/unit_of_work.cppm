/**
 * @brief Coroutine unit-of-work transaction boundary with automatic rollback
 *        and post-commit callbacks.
 */
export module cnetboot.framework.transaction.unit_of_work;

import std;
import cnetmod.coro.task;

export namespace cnetboot::framework::transaction {

class transaction_backend
{
public:
    virtual ~transaction_backend() = default;

    [[nodiscard]] virtual auto begin()
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto commit()
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto rollback()
        -> cnetmod::task<void> = 0;
};

class transaction_scope
{
public:
    void after_commit(std::function<cnetmod::task<void>()> hook)
    {
        after_commit_hooks_.push_back(std::move(hook));
    }

    [[nodiscard]] auto hooks() const noexcept
        -> const std::vector<std::function<cnetmod::task<void>()>>&
    {
        return after_commit_hooks_;
    }

private:
    std::vector<std::function<cnetmod::task<void>()>> after_commit_hooks_;
};

class unit_of_work
{
public:
    explicit unit_of_work(transaction_backend& backend) noexcept
        : backend_{&backend}
    {
    }

    template <typename T, typename Fn>
    [[nodiscard]] auto execute(Fn&& fn)
        -> cnetmod::task<std::expected<T, std::string>>
    {
        const auto started = co_await backend_->begin();
        if (!started)
            co_return std::unexpected{started.error()};

        transaction_scope scope;
        std::expected<T, std::string> result{std::unexpect, std::string{"uninitialized"}};
        try
        {
            result = co_await fn(scope);
        }
        catch (const std::exception& ex)
        {
            result = std::unexpected{std::string{ex.what()}};
        }
        catch (...)
        {
            result = std::unexpected{std::string{"unknown transaction exception"}};
        }

        if (!result)
        {
            co_await backend_->rollback();
            co_return std::unexpected{result.error()};
        }

        const auto committed = co_await backend_->commit();
        if (!committed)
        {
            co_await backend_->rollback();
            co_return std::unexpected{committed.error()};
        }

        for (const auto& hook : scope.hooks())
            if (hook)
                co_await hook();

        co_return result;
    }

private:
    transaction_backend* backend_;
};

} // namespace cnetboot::framework::transaction
