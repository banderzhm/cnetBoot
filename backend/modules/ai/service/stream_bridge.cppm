export module cnetboot.ai.service.stream_bridge;

import std;
import cnetmod.ai;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetboot.ai.domain.llm_contract;

export namespace cnetboot::ai::detail {

struct raw_stream_failure
{
    std::string detail;
};

using raw_stream_event = std::variant<reasoning_delta, content_delta, llm_completion, raw_stream_failure>;

[[nodiscard]] auto bridge_model_stream(cnetmod::ai::chat_model& model, cnetmod::ai::chat_request wire)
    -> cnetmod::async_generator<raw_stream_event>;

} // namespace cnetboot::ai::detail

namespace cnetboot::ai::detail {
namespace {

struct bridge_state
{
    std::deque<raw_stream_event> pending;
    std::coroutine_handle<> consumer{};
    std::coroutine_handle<> producer{};
    bool done{false};
    bool cancelled{false};
    std::optional<cnetmod::ai::chat_response> response;
    std::optional<std::string> error;
    std::string reasoning;
};

struct yield_to_consumer
{
    std::shared_ptr<bridge_state> state;

    auto await_ready() const noexcept -> bool
    {
        return false;
    }

    auto await_suspend(std::coroutine_handle<> self) noexcept -> std::coroutine_handle<>
    {
        if (state->cancelled)
            return self;
        state->producer = self;
        auto next = std::exchange(state->consumer, {});
        return next ? next : std::noop_coroutine();
    }

    auto await_resume() const noexcept -> bool
    {
        return !state->cancelled;
    }
};

struct resume_producer
{
    std::shared_ptr<bridge_state> state;

    auto await_ready() const noexcept -> bool
    {
        return state->done || !state->pending.empty();
    }

    auto await_suspend(std::coroutine_handle<> self) noexcept -> std::coroutine_handle<>
    {
        state->consumer = self;
        auto prod = std::exchange(state->producer, {});
        return prod ? prod : std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

struct bridge_driver
{
    struct promise_type
    {
        std::shared_ptr<bridge_state> state;

        auto get_return_object() noexcept -> bridge_driver
        {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        auto initial_suspend() noexcept -> std::suspend_always
        {
            return {};
        }

        struct final_awaiter
        {
            auto await_ready() const noexcept -> bool
            {
                return false;
            }

            auto await_suspend(std::coroutine_handle<promise_type> self) noexcept -> std::coroutine_handle<>
            {
                auto owned = std::move(self.promise().state);
                self.destroy();
                if (!owned)
                    return std::noop_coroutine();
                owned->done = true;
                owned->producer = {};
                if (owned->cancelled)
                    return std::noop_coroutine();
                auto next = std::exchange(owned->consumer, {});
                return next ? next : std::noop_coroutine();
            }

            void await_resume() const noexcept {}
        };

        auto final_suspend() noexcept -> final_awaiter
        {
            return {};
        }
        void return_void() noexcept {}
        void unhandled_exception() noexcept
        {
            if (state && !state->error)
                state->error = "unhandled stream exception";
        }
    };

    std::coroutine_handle<promise_type> handle;
};

struct cancel_guard
{
    std::shared_ptr<bridge_state> state;

    ~cancel_guard()
    {
        if (!state || state->done)
            return;
        state->cancelled = true;
        state->consumer = {};
        if (auto prod = std::exchange(state->producer, {}))
            prod.resume();
    }
};

auto start_producer(
    std::shared_ptr<bridge_state> state,
    cnetmod::ai::chat_model* model,
    cnetmod::ai::chat_request wire) -> bridge_driver
{
    auto on_chunk = [state](const cnetmod::ai::chat_chunk& chunk) -> cnetmod::task<bool> {
        if (state->cancelled)
            co_return false;

        bool emitted = false;
        if (!chunk.delta_reasoning_content.empty())
        {
            state->reasoning += chunk.delta_reasoning_content;
            state->pending.emplace_back(reasoning_delta{chunk.delta_reasoning_content});
            emitted = true;
        }
        if (!chunk.delta_content.empty())
        {
            state->pending.emplace_back(content_delta{chunk.delta_content});
            emitted = true;
        }
        co_return emitted ? co_await yield_to_consumer{state} : true;
    };

    if (auto result = co_await model->stream(std::move(wire), std::move(on_chunk)))
        state->response = std::move(*result);
    else
        state->error = std::move(result.error());
    co_return;
}

} // namespace

auto bridge_model_stream(cnetmod::ai::chat_model& model, cnetmod::ai::chat_request wire)
    -> cnetmod::async_generator<raw_stream_event>
{
    auto state = std::make_shared<bridge_state>();
    auto driver = start_producer(state, &model, std::move(wire));
    driver.handle.promise().state = state;
    state->producer = driver.handle;
    cancel_guard guard{state};

    while (true)
    {
        while (!state->pending.empty())
        {
            auto event = std::move(state->pending.front());
            state->pending.pop_front();
            co_yield std::move(event);
        }
        if (state->done)
            break;
        co_await resume_producer{state};
    }

    if (state->error)
    {
        co_yield raw_stream_failure{std::move(*state->error)};
        co_return;
    }

    if (!state->response)
    {
        co_yield raw_stream_failure{"stream ended without completion"};
        co_return;
    }

    const auto& resp = *state->response;
    std::string reasoning = !resp.choices.empty() && !resp.choices.front().msg.reasoning_content.empty()
        ? resp.choices.front().msg.reasoning_content
        : std::move(state->reasoning);

    co_yield llm_completion{
        .content = std::string{resp.content()},
        .reasoning_content = std::move(reasoning),
        .tokens_in = resp.token_usage.prompt_tokens,
        .tokens_out = resp.token_usage.completion_tokens,
    };
}

} // namespace cnetboot::ai::detail
