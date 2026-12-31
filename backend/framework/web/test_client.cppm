/**
 * @brief Zero-port in-process HTTP test client driving the real cnetmod router
 *        and full middleware onion chain deterministically inside unit tests.
 */
export module cnetboot.framework.web.test_client;

import std;
import cnetmod.core.socket;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.coro.spawn;
import cnetmod.io.io_context;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetmod.protocol.http.semantics;

export namespace cnetboot::framework::web {

struct test_response
{
    int status{};
    std::string body;
    cnetmod::http::header_map headers;
    bool stream_cancelled{};

    [[nodiscard]] auto header(std::string_view name) const -> std::string_view
    {
        for (const auto& [k, v] : headers)
        {
            if (k.size() != name.size())
                continue;
            bool match = true;
            for (std::size_t i = 0; i < k.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(k[i])) !=
                    std::tolower(static_cast<unsigned char>(name[i])))
                {
                    match = false;
                    break;
                }
            }
            if (match)
                return v;
        }
        return {};
    }

    [[nodiscard]] auto json() const -> std::optional<cnetmod::json::document>
    {
        auto parsed = cnetmod::json::parse_document(body);
        if (!parsed)
            return std::nullopt;
        return std::move(*parsed);
    }
};

class test_client
{
public:
    explicit test_client(
        cnetmod::http::router& routes,
        std::vector<cnetmod::http::middleware_fn> middleware = {})
        : routes_{&routes},
          middleware_{std::move(middleware)}
    {}

    auto with_default_header(std::string key, std::string value) -> test_client&
    {
        default_headers_[std::move(key)] = std::move(value);
        return *this;
    }

    [[nodiscard]] auto request(
        std::string_view method,
        std::string_view target,
        std::string body = {},
        cnetmod::http::header_map extra_headers = {},
        bool http2 = false,
        std::shared_ptr<cnetmod::http::request_body_stream> stream = {}) const -> test_response
    {
        if (cnetmod::io_context::current())
            throw std::logic_error("Use co_await request_async inside an event loop");
        auto io = cnetmod::make_io_context();
        std::optional<test_response> result;
        std::exception_ptr failure;
        auto run = [&]() -> cnetmod::task<void> {
            try
            {
                result = co_await request_async(
                    std::string{method},
                    std::string{target},
                    std::move(body),
                    std::move(extra_headers),
                    http2,
                    std::move(stream));
            }
            catch (...)
            {
                failure = std::current_exception();
            }
            io->stop();
        };
        cnetmod::spawn(*io, run());
        io->run();
        if (failure)
            std::rethrow_exception(failure);
        return std::move(result.value());
    }

    [[nodiscard]] auto request_async(
        std::string method,
        std::string target,
        std::string body = {},
        cnetmod::http::header_map extra_headers = {},
        bool http2 = false,
        std::shared_ptr<cnetmod::http::request_body_stream> stream = {}) const
        -> cnetmod::task<test_response>
    {
        auto* io = cnetmod::io_context::current();
        if (!io)
            throw std::logic_error("request_async requires a running io_context");
        cnetmod::socket peer;
        cnetmod::http::response resp;
        if (http2)
            resp.set_version(cnetmod::http::http_version::http_2);

        cnetmod::http::header_map headers = default_headers_;
        for (auto& [k, v] : extra_headers)
            headers[k] = std::move(v);

        std::string_view path_only = target;
        if (const auto qpos = target.find('?'); qpos != std::string_view::npos)
            path_only = path_only.substr(0, qpos);

        auto matched = routes_->match(method, path_only);
        cnetmod::http::route_params params = matched ? matched->params : cnetmod::http::route_params{};

        cnetmod::http::request_context
            ctx{*io, peer, method, target, headers, body, resp, std::move(params), std::move(stream)};

        auto terminal = [&matched, &ctx]() -> cnetmod::task<void> {
            if (!matched)
            {
                ctx.text(cnetmod::http::status::not_found, "Not Found");
                co_return;
            }
            if (matched->handler)
                co_await matched->handler(ctx);
            else if (matched->sync_handler)
                matched->sync_handler(ctx);
        };

        auto run_chain = [&](auto&& self, std::size_t idx) -> cnetmod::task<void> {
            if (idx >= middleware_.size())
            {
                co_await terminal();
                co_return;
            }
            co_await middleware_[idx](ctx, [&]() -> cnetmod::task<void> { co_await self(self, idx + 1); });
        };

        co_await run_chain(run_chain, 0);

        std::string response_body{resp.body()};
        bool stream_cancelled = false;
        if (auto source = resp.take_body_source())
        {
            cnetmod::cancel_token token;
            while (auto chunk = co_await source->next(token))
            {
                if (!chunk->empty())
                    response_body.append(reinterpret_cast<const char*>(chunk->data()), chunk->size());
            }
            stream_cancelled = token.is_cancelled();
        }

        co_return test_response{
            .status = resp.status_code(),
            .body = std::move(response_body),
            .headers = resp.headers(),
            .stream_cancelled = stream_cancelled,
        };
    }

    [[nodiscard]] auto get(std::string_view target, cnetmod::http::header_map headers = {}) const
        -> test_response
    {
        return request("GET", target, {}, std::move(headers));
    }

    [[nodiscard]] auto post_json(
        std::string_view target,
        const cnetmod::json::document& payload,
        cnetmod::http::header_map headers = {}) const -> test_response
    {
        headers["Content-Type"] = "application/json";
        return request(
            "POST",
            target,
            cnetmod::json::write_document(payload).value_or("{}"),
            std::move(headers));
    }

    [[nodiscard]] auto patch_json(
        std::string_view target,
        const cnetmod::json::document& payload,
        cnetmod::http::header_map headers = {}) const -> test_response
    {
        headers["Content-Type"] = "application/json";
        return request(
            "PATCH",
            target,
            cnetmod::json::write_document(payload).value_or("{}"),
            std::move(headers));
    }

    [[nodiscard]] auto del(std::string_view target, cnetmod::http::header_map headers = {}) const
        -> test_response
    {
        return request("DELETE", target, {}, std::move(headers));
    }

    [[nodiscard]] auto options(std::string_view target, cnetmod::http::header_map headers = {}) const
        -> test_response
    {
        return request("OPTIONS", target, {}, std::move(headers));
    }

private:
    cnetmod::http::router* routes_;
    std::vector<cnetmod::http::middleware_fn> middleware_;
    cnetmod::http::header_map default_headers_;
};

} // namespace cnetboot::framework::web
