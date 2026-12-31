/**
 * @brief Coroutine unit-of-work transaction boundary with automatic rollback
 *        and post-commit callbacks.
 */
export module cnetboot.framework.transaction.unit_of_work;

import std;
import cnetmod.coro.task;

export namespace cnetboot::framework::transaction {

enum class transaction_state
{
    not_started,
    aborted,
    committed,
    commit_unknown
};

struct transaction_report
{
    transaction_state state{transaction_state::not_started};
    bool rollback_failed{};
    std::size_t failed_hooks{};
};

class transaction_backend
{
public:
    virtual ~transaction_backend() = default;
    // A transport failure after COMMIT was sent cannot prove an abort.
    virtual auto ambiguous_commit() const noexcept -> bool
    {
        return false;
    }

    [[nodiscard]] virtual auto begin() -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto commit() -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto rollback() -> cnetmod::task<void> = 0;
};

class transaction_scope
{
public:
    void mark_rollback_only() noexcept
    {
        rollback_only_ = true;
    }
    auto rollback_only() const noexcept -> bool
    {
        return rollback_only_;
    }

    void after_commit(std::function<cnetmod::task<void>()> hook)
    {
        after_commit_hooks_.push_back(std::move(hook));
    }

    auto take_hooks() noexcept
    {
        return std::move(after_commit_hooks_);
    }

    [[nodiscard]] auto hooks() const noexcept -> const std::vector<std::function<cnetmod::task<void>()>>&
    {
        return after_commit_hooks_;
    }

private:
    bool rollback_only_{};
    std::vector<std::function<cnetmod::task<void>()>> after_commit_hooks_;
};

class unit_of_work
{
public:
    explicit unit_of_work(transaction_backend& backend) noexcept
        : backend_{&backend}
    {}

    template <typename T, typename Fn>
    [[nodiscard]] auto execute(Fn&& fn, transaction_report* report = nullptr)
        -> cnetmod::task<std::expected<T, std::string>>
    {
        transaction_report local;
        auto& outcome = report ? *report : local;
        outcome = {};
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

        if (result && scope.rollback_only())
            result = std::unexpected{std::string{"Transaction marked rollback-only"}};
        bool unknown = false;
        if (result)
        {
            try
            {
                auto committed = co_await backend_->commit();
                if (!committed)
                {
                    unknown = backend_->ambiguous_commit();
                    result = std::unexpected(std::move(committed.error()));
                }
            }
            catch (...)
            {
                unknown = true;
                result = std::unexpected(std::string{"COMMIT threw"});
            }
        }
        if (!result)
        {
            outcome.state = unknown ? transaction_state::commit_unknown : transaction_state::aborted;
            try
            {
                co_await backend_->rollback();
            }
            catch (...)
            {
                outcome.rollback_failed = true;
            }
            if (unknown)
                co_return std::unexpected(
                    std::string{"Commit outcome unknown; reconcile before retry: "} + result.error());
            if (outcome.rollback_failed)
                co_return std::unexpected(std::string{"Rollback failed: "} + result.error());
            co_return std::unexpected(std::move(result.error()));
        }

        outcome.state = transaction_state::committed;
        // A callback can no longer change the transaction outcome.
        auto hooks = scope.take_hooks();
        for (auto& hook : hooks)
        {
            if (!hook)
                continue;
            try
            {
                co_await hook();
            }
            catch (...)
            {
                ++outcome.failed_hooks;
                if (!report)
                    std::println(std::cerr, "cnetBoot: after_commit hook failed after successful commit");
            }
        }

        co_return result;
    }

private:
    transaction_backend* backend_;
};

// An operation owns a new backend per top-level call. Nested operations
// receive the same pinned backend and scope through the explicit context.
template <class Backend>
struct transaction_context
{
    Backend& backend;
    transaction_scope& scope;
};

template <class T, class Factory, class Operation>
auto transactional(Factory factory, Operation operation)
{
    using backend_type = typename std::invoke_result_t<Factory>::element_type;
    using context = transaction_context<backend_type>;
    return [factory = std::move(factory), operation = std::move(operation)](
               auto input,
               context* parent = nullptr,
               transaction_report* report = nullptr) -> cnetmod::task<std::expected<T, std::string>> {
        if (parent)
        {
            try
            {
                auto result = co_await operation(*parent, input);
                if (!result)
                    parent->scope.mark_rollback_only();
                co_return result;
            }
            catch (...)
            {
                parent->scope.mark_rollback_only();
                throw;
            }
        }
        auto backend = factory();
        if (!backend)
            co_return std::unexpected(std::string{"Missing transaction backend"});
        unit_of_work work{*backend};
        auto invoke = [&](transaction_scope& scope) -> cnetmod::task<std::expected<T, std::string>> {
            context current{*backend, scope};
            co_return co_await operation(current, input);
        };
        co_return co_await work.execute<T>(invoke, report);
    };
}

} // namespace cnetboot::framework::transaction
