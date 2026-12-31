export module cnetboot.framework.web.rpc_client;

#ifdef CNETBOOT_WITH_GRPC
import std;
import cnetmod.protocol.grpc;
import cnetmod.protocol.http;
import cnetmod.io.io_context;
import cnetmod.coro.cancel;
import cnetmod.coro.timer;
import cnetmod.coro.task;
import cnetboot.framework.web.wire;

export namespace cnetboot::framework::web::rpc {
namespace grpc = cnetmod::grpc;
namespace gov = cnetmod::grpc::governance;

struct options
{
    std::chrono::milliseconds timeout{5000};
    grpc::metadata metadata;
    bool idempotent{};
    wire::call parent;
};

// Each instance belongs to one event loop. Discovery snapshots can be
// replaced while outstanding calls retain their leases.
class client
{
    // A timeout must cancel only this attempt, never its caller.
    struct attempt_token
    {
        cnetmod::cancel_token child;
        struct cancel_child
        {
            cnetmod::cancel_token* token;
            void operator()() const noexcept
            {
                token->cancel();
            }
        };
        std::stop_callback<cancel_child> subscription;
        explicit attempt_token(cnetmod::cancel_token* parent)
            : subscription(parent ? parent->child_stop_token() : std::stop_token{}, cancel_child{&child})
        {}
    };

    template <class Result, class Operation>
    auto bounded(std::chrono::steady_clock::time_point until, cnetmod::cancel_token* parent, Operation run)
        -> cnetmod::task<std::expected<Result, grpc::status>>
    {
        attempt_token attempt{parent};
        std::optional<std::expected<Result, grpc::status>> result;
        auto operation = [&]() -> cnetmod::task<std::expected<int, std::error_code>> {
            result.emplace(co_await run(attempt.child));
            co_return 0;
        };
        auto completed = co_await cnetmod::with_deadline(
            loop_,
            cnetmod::deadline::at(until),
            operation(),
            attempt.child);
        if (parent && parent->is_cancelled())
            co_return std::unexpected(
                grpc::make_status(
                    parent->reason() == cnetmod::cancellation_reason::deadline_exceeded
                        ? grpc::status_code::deadline_exceeded
                        : grpc::status_code::cancelled,
                    "Parent cancelled"));
        if (!completed || !result || std::chrono::steady_clock::now() >= until)
            co_return std::unexpected(
                grpc::make_status(grpc::status_code::deadline_exceeded, "RPC timeout"));
        co_return std::move(*result);
    }

    struct host
    {
        gov::circuit_breaker breaker;
        std::vector<std::unique_ptr<grpc::client>> idle;
        unsigned active{};
    };

    cnetmod::io_context& loop_;
    gov::static_discovery discovery_;
    gov::load_balancer balancer_;
    gov::retry_policy retry_;
    gov::retry_budget budget_;
    grpc::client_options config_;
    std::map<std::string, std::shared_ptr<host>> hosts_;
    std::string service_;

public:
    client(
        cnetmod::io_context& loop,
        std::string service,
        std::vector<gov::endpoint> peers,
        grpc::client_options config = {},
        gov::retry_policy retry = {})
        : loop_(loop),
          discovery_(std::move(peers)),
          retry_(retry),
          config_(std::move(config)),
          service_(std::move(service))
    {
        config_.http.follow_redirects = false;
        config_.http.version_pref = cnetmod::http::http_version_preference::http2_only;
    }

    void replace(std::vector<gov::endpoint> peers)
    {
        std::erase_if(hosts_, [&](const auto& pair) {
            return std::ranges::find(peers, pair.first, &gov::endpoint::url) == peers.end();
        });
        discovery_.replace_snapshot(std::move(peers));
    }

    // A stream occupies one admitted endpoint. Never replay a partially
    // completed stream: earlier messages may already have committed.
    template <class Reply, class Request, class Producer, class Consumer>
    auto duplex(std::string method, Producer next, Consumer accept, options opts = {})
        -> cnetmod::task<std::expected<void, grpc::status>>
    {
        using enum grpc::status_code;
        using clock = std::chrono::steady_clock;
        auto until = std::min(opts.parent.deadline, clock::now() + opts.timeout);
        cnetmod::cancel_token local;
        auto& token = opts.parent.cancellation ? *opts.parent.cancellation : local;
        if (token.is_cancelled())
            co_return std::unexpected(grpc::make_status(cancelled, "Cancelled"));
        if (clock::now() >= until)
            co_return std::unexpected(grpc::make_status(deadline_exceeded, "Expired"));
        if (opts.parent.cancelled())
            co_return std::unexpected(grpc::make_status(cancelled, "Parent stream closed"));
        auto path = wire::stream_name("/" + service_ + "/" + method);
        if (path.empty())
            co_return std::unexpected(grpc::make_status(invalid_argument, "Invalid service"));
        grpc::streaming_request request;
        request.service = path.substr(1, path.rfind('/') - 1);
        request.method = std::move(method);
        request.headers = std::move(opts.metadata);
        if (!opts.parent.traceparent.empty())
        {
            request.headers.erase("traceparent");
            request.headers.emplace("traceparent", opts.parent.traceparent);
        }
        auto peers = discovery_.snapshot();
        while (auto peer = balancer_.pick(peers))
        {
            auto& slot = hosts_[peer->url];
            if (!slot)
                slot = std::make_shared<host>();
            auto target = slot;
            if (target->active >= 32 || !target->breaker.try_acquire())
            {
                std::erase_if(peers, [&](const auto& e) { return e.url == peer->url; });
                continue;
            }
            struct admission
            {
                std::shared_ptr<host> target;
                bool failed{true};
                ~admission()
                {
                    --target->active;
                    if (failed)
                        target->breaker.record_failure();
                    else
                        target->breaker.record_success();
                }
            } guard{target};
            ++target->active;
            grpc::client connection(loop_, peer->url, config_);
            auto exchange = [&](grpc::stream_reader& read,
                                const grpc::call_context&) -> grpc::response_stream {
                while (auto item = co_await next())
                {
                    auto body = wire::message<Request>{}.serialize(*item);
                    auto bytes = std::as_bytes(std::span{body});
                    co_yield grpc::byte_buffer(bytes.begin(), bytes.end());
                    auto reply = co_await read();
                    if (!reply)
                    {
                        co_yield std::unexpected(reply.error());
                        co_return;
                    }
                    if (!*reply)
                    {
                        co_yield std::unexpected(grpc::make_status(data_loss, "Missing stream reply"));
                        co_return;
                    }
                    auto& data = **reply;
                    auto result = wire::message<Reply>{}.parse(
                        data.empty()
                            ? std::string_view{}
                            : std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
                    if (!result)
                    {
                        co_yield std::unexpected(grpc::make_status(data_loss, "Invalid stream reply"));
                        co_return;
                    }
                    co_await accept(std::move(*result));
                }
            };
            request.timeout = std::chrono::ceil<std::chrono::milliseconds>(until - clock::now());
            if (request.timeout.count() <= 0)
                co_return std::unexpected(grpc::make_status(deadline_exceeded, "Expired"));
            auto result = co_await bounded<grpc::streaming_response>(
                until,
                opts.parent.cancellation,
                [&](cnetmod::cancel_token& child) {
                    return connection.duplex(std::move(request), exchange, child);
                });
            guard.failed = !result &&
                (result.error().code == unavailable || result.error().code == deadline_exceeded);
            if (!result)
                co_return std::unexpected(result.error());
            if (!result->messages.empty())
                co_return std::unexpected(grpc::make_status(data_loss, "Unexpected reply"));
            co_return std::expected<void, grpc::status>{};
        }
        co_return std::unexpected(grpc::make_status(unavailable, "No available stream endpoint"));
    }

    template <class Reply, class Request = wire::empty_request>
    auto invoke(std::string method, Request request = {}, options opts = {})
        -> cnetmod::task<std::expected<Reply, grpc::status>>
    {
        using enum grpc::status_code;
        using clock = std::chrono::steady_clock;
        const auto until = std::min(opts.parent.deadline, clock::now() + opts.timeout);
        cnetmod::cancel_token local;
        auto& token = opts.parent.cancellation ? *opts.parent.cancellation : local;
        if (!opts.parent.traceparent.empty())
        {
            grpc::metadata source{{"traceparent", opts.parent.traceparent}};
            if (auto parent = grpc::extract_trace_context(source))
            {
                opts.metadata.erase("traceparent");
                (void)grpc::inject_trace_context(opts.metadata, *parent);
            }
        }
        auto body = wire::message<Request>{}.serialize(request);
        auto raw = std::as_bytes(std::span{body});
        grpc::unary_request call{
            .service = service_,
            .method = std::move(method),
            .headers = std::move(opts.metadata),
            .payload = grpc::byte_buffer(raw.begin(), raw.end())
        };
        for (unsigned attempt = 1;; ++attempt)
        {
            if (token.is_cancelled() || (opts.parent.cancelled() && clock::now() < until))
                co_return std::unexpected(grpc::make_status(cancelled, "Cancelled"));
            if (clock::now() >= until)
                co_return std::unexpected(grpc::make_status(deadline_exceeded, "Expired"));
            auto peer = balancer_.pick(discovery_);
            if (!peer)
                co_return std::unexpected(grpc::make_status(unavailable, "No healthy endpoint"));
            auto& entry = hosts_[peer->url];
            if (!entry)
                entry = std::make_shared<host>();
            auto target = entry;
            if (target->active >= 32 || !target->breaker.try_acquire())
            {
                auto candidates = discovery_.snapshot();
                std::erase_if(candidates, [&](const auto& e) { return e.url == peer->url; });
                auto alternate = balancer_.pick(candidates);
                if (!alternate)
                    co_return std::unexpected(grpc::make_status(unavailable, "Endpoint unavailable"));
                peer = std::move(alternate);
                auto& fallback = hosts_[peer->url];
                if (!fallback)
                    fallback = std::make_shared<host>();
                target = fallback;
                if (target->active >= 32 || !target->breaker.try_acquire())
                    co_return std::unexpected(grpc::make_status(unavailable, "Endpoint unavailable"));
            }
            auto& pool = target->idle;
            auto connection = pool.empty() ? std::make_unique<grpc::client>(loop_, peer->url, config_)
                                           : std::move(pool.back());
            if (!pool.empty())
                pool.pop_back();
            call.timeout = std::chrono::ceil<std::chrono::milliseconds>(until - clock::now());
            ++target->active;
            using outcome = std::expected<grpc::unary_response, grpc::status>;
            std::optional<outcome> response;
            try
            {
                response.emplace(
                    co_await bounded<grpc::unary_response>(
                        until,
                        opts.parent.cancellation,
                        [&](cnetmod::cancel_token& child) { return connection->unary(call, child); }));
            }
            catch (...)
            {
                --target->active;
                target->breaker.record_failure();
                throw;
            }
            --target->active;
            auto& result = *response;
            if (result)
            {
                target->breaker.record_success();
                budget_.record_success();
                if (pool.size() < 8)
                    pool.push_back(std::move(connection));
                if (clock::now() >= until)
                    co_return std::unexpected(grpc::make_status(deadline_exceeded, "Expired"));
                auto& payload = result->payload;
                auto dto = wire::message<Reply>{}.parse(
                    {reinterpret_cast<const char*>(payload.data()), payload.size()});
                if (!dto)
                    co_return std::unexpected(grpc::make_status(data_loss, "Invalid response"));
                co_return std::move(*dto);
            }
            connection->close();
            auto code = result.error().code;
            if (code == unavailable || code == deadline_exceeded)
                target->breaker.record_failure();
            else
                target->breaker.record_success();
            if (!opts.idempotent || !retry_.allows_retry(code, attempt) || !budget_.try_acquire())
                co_return std::unexpected(result.error());
            auto delay = retry_.backoff_for(attempt - 1);
            if (clock::now() + delay >= until)
                co_return std::unexpected(result.error());
            co_await cnetmod::async_sleep(loop_, delay);
        }
    }
};
} // namespace cnetboot::framework::web::rpc
#endif
