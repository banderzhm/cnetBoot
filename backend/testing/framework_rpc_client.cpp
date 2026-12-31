import std;
#ifdef TEST_RPC
import cnetmod.io;
import cnetmod.core.net_init;
import cnetmod.coro;
import cnetmod.protocol.grpc;
import cnetboot.framework.web.rpc_client;
import cnetboot.framework.web.wire;
import cnetboot.ai.dto.llm_dto;
#endif

int main(int argc, char** argv)
{
#ifdef TEST_RPC
    namespace rpc = cnetboot::framework::web::rpc;
    using response = cnetboot::ai::dto::llm_catalog_response;
    using enum cnetmod::grpc::status_code;
    cnetmod::net_init network;
    auto io = cnetmod::make_io_context();
    rpc::client client{*io, "cnetboot.v1.AiService", {}};
    int rc = 1;
    auto run = [&]() -> cnetmod::task<void> {
        auto test = [&]() -> cnetmod::task<int> {
            auto missing = co_await client.invoke<response>("ListLlmProviders");
            if (missing || missing.error().code != unavailable)
                co_return 2;
            auto expired = co_await client.invoke<response>(
                "ListLlmProviders",
                cnetboot::framework::web::wire::empty_request{},
                {.timeout = std::chrono::milliseconds{0}});
            if (expired || expired.error().code != deadline_exceeded)
                co_return 3;
            cnetmod::cancel_token token;
            token.cancel();
            auto cancelled_call = co_await client.invoke<response>(
                "ListLlmProviders",
                cnetboot::framework::web::wire::empty_request{},
                {.parent = {.cancellation = &token}});
            if (cancelled_call || cancelled_call.error().code != cancelled)
                co_return 4;
            if (argc == 3 && std::string_view(argv[1]) == "--stall")
            {
                using empty = cnetboot::framework::web::wire::empty_request;
                client.replace({{"local", argv[2]}});
                cnetmod::cancel_token parent;
                for (int mode = 0; mode < 3; ++mode)
                {
                    rpc::options opts{.timeout = std::chrono::milliseconds(120)};
                    if (mode != 0)
                        opts.parent.cancellation = &parent;
                    auto start = std::chrono::steady_clock::now();
                    if (mode == 2)
                    {
                        auto next = []() -> cnetmod::task<std::optional<empty>> {
                            co_return empty{};
                        };
                        auto consume = [](response) -> cnetmod::task<void> {
                            co_return;
                        };
                        auto result = co_await client.duplex<response, empty>(
                            "ListLlmProviders",
                            next,
                            consume,
                            opts);
                        if (result || result.error().code != deadline_exceeded)
                            co_return 8;
                    }
                    else
                    {
                        auto result = co_await client.invoke<response>("ListLlmProviders", empty{}, opts);
                        if (result || result.error().code != deadline_exceeded)
                        {
                            std::println(
                                std::cerr,
                                "Unexpected unary result in mode {}: {}",
                                mode,
                                result ? "success" : result.error().message);
                            co_return 9;
                        }
                    }
                    auto elapsed = std::chrono::steady_clock::now() - start;
                    if (parent.is_cancelled() || elapsed < std::chrono::milliseconds(70) ||
                        elapsed > std::chrono::milliseconds(1200))
                        co_return 10;
                }
                int stopped = 0;
                auto child = [&]() -> cnetmod::task<int> {
                    rpc::options opts{.timeout = std::chrono::milliseconds(1500)};
                    opts.parent.cancellation = &parent;
                    auto result = co_await client.invoke<response>("ListLlmProviders", empty{}, opts);
                    if (!result && result.error().code == cancelled)
                        ++stopped;
                    co_return 0;
                };
                auto cancel = [&]() -> cnetmod::task<int> {
                    co_await cnetmod::async_sleep(*io, std::chrono::milliseconds(80));
                    parent.cancel();
                    co_return 0;
                };
                auto start = std::chrono::steady_clock::now();
                (void)co_await cnetmod::when_all(child(), child(), cancel());
                if (stopped != 2 || std::chrono::steady_clock::now() - start >= std::chrono::seconds(1))
                    co_return 11;
                std::println("PASS independent deadlines and shared parent cancellation");
            }
            if (argc == 2)
            {
                client.replace({{"server", argv[1]}});
                for (int i = 0; i < 3; ++i)
                {
                    auto reply = co_await client.invoke<response>("ListLlmProviders");
                    if (!reply)
                    {
                        std::println(std::cerr, "Client error: {}", reply.error().message);
                        co_return 5;
                    }
                }
                using empty = cnetboot::framework::web::wire::empty_request;
                int sent{}, received{};
                auto next = [&]() -> cnetmod::task<std::optional<empty>> {
                    if (sent == 4 || sent != received)
                        co_return std::nullopt;
                    ++sent;
                    co_return empty{};
                };
                auto consume = [&](response) -> cnetmod::task<void> {
                    ++received;
                    co_return;
                };
                auto streamed = co_await client.duplex<response, empty>("ListLlmProviders", next, consume);
                if (!streamed || received != 4)
                {
                    if (!streamed)
                        std::println(std::cerr, "Stream error: {}", streamed.error().message);
                    co_return 7;
                }
                std::println("PASS typed C++ stream with four alternating messages");
                client.replace({{"a", "http://127.0.0.1:1", 2}, {"b", argv[1]}});
                auto fallback = co_await client.invoke<response>(
                    "ListLlmProviders",
                    cnetboot::framework::web::wire::empty_request{},
                    {.idempotent = true});
                if (!fallback)
                    co_return 6;
                std::println("PASS native C++ RPC calls, discovery refresh and failover");
            }
            co_return 0;
        };
        rc = co_await test();
        io->stop();
    };
    cnetmod::spawn(*io, run());
    io->run();
    return rc;
#else
    return 0;
#endif
}
