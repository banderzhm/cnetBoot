export module cnetboot.ai.service.llm_service;

import std;
import cnetmod.coro.generator;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.ai.domain.llm_contract;

export namespace cnetboot::ai {

using llm_delta_sink = std::function<cnetmod::task<bool>(std::string_view)>;


class llm_service
{
public:
    llm_service() = default;
    llm_service(const llm_service&) = delete;
    llm_service(llm_service&&) = delete;
    auto operator=(const llm_service&) -> llm_service& = delete;
    auto operator=(llm_service&&) -> llm_service& = delete;
    virtual ~llm_service() = default;


    [[nodiscard]] virtual auto configured() const noexcept -> bool
    {
        return true;
    }


    [[nodiscard]] virtual auto complete(const llm_request& request)
        -> cnetmod::task<std::expected<llm_completion,
            cnetboot::framework::error::error_code>> = 0;


    [[nodiscard]] virtual auto stream_events(llm_request request)
        -> cnetmod::async_generator<llm_stream_event>
    {
        auto result = co_await complete(request);
        if (!result)
        {
            co_yield stream_error{result.error()};
            co_return;
        }
        if (!result->reasoning_content.empty())
            co_yield reasoning_delta{result->reasoning_content};
        if (!result->content.empty())
            co_yield content_delta{result->content};
        co_yield std::move(*result);
    }


    [[nodiscard]] virtual auto stream(const llm_request& request, const llm_delta_sink& sink)
        -> cnetmod::task<std::expected<llm_completion,
            cnetboot::framework::error::error_code>>
    {
        auto events = stream_events(request);
        llm_completion partial;
        while (auto event = co_await events.next())
        {
            if (const auto* r = std::get_if<reasoning_delta>(&*event))
            {
                partial.reasoning_content += r->text;
            }
            else if (const auto* c = std::get_if<content_delta>(&*event))
            {
                partial.content += c->text;
                if (sink && !co_await sink(c->text))
                    co_return partial;
            }
            else if (auto* done = std::get_if<llm_completion>(&*event))
            {
                co_return std::move(*done);
            }
            else if (const auto* err = std::get_if<stream_error>(&*event))
            {
                co_return std::unexpected{err->code};
            }
        }
        co_return partial;
    }
};


class unavailable_llm_service final : public llm_service
{
public:
    [[nodiscard]] auto configured() const noexcept -> bool override
    {
        return false;
    }

    [[nodiscard]] auto complete(const llm_request&)
        -> cnetmod::task<std::expected<llm_completion,
            cnetboot::framework::error::error_code>> override;
};

} // namespace cnetboot::ai
