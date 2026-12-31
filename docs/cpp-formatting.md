# C++ formatting

Use the repository .clang-format for C++ sources and module interfaces. The reference
formatter is clang-format 23.1.7. Point the editor at that binary if its bundled
formatter rejects any of the bracket options. Keep generated files and SDK sources
out of formatting changes.

- Use four spaces, with a 108-column target. Keep a short call together.
- Break long calls after the opening parenthesis and put one argument on each line.
  Continuations use a fixed indent even when the receiver name is long.
- Keep the lambda opening brace with its signature. For long captures, assign a
  named lambda before passing it to the callback API.
- Start function, type and control block braces on their own lines. Keep module
  imports and platform includes in their original order.

## Coroutine with a retry callback

From [Redis Streams](../backend/framework/mq/redis_stream_queue.cpp).

```cpp
    co_return co_await detail::retry_on_jitter<std::string>(
        cnetmod::io_context::current(),
        3,
        std::chrono::milliseconds{150},
        [&]() -> cnetmod::task<std::expected<std::string, std::string>> {
            cnetmod::redis::stream_fields fields{{"envelope", envelope}};
            const cnetmod::redis::xadd_options trim{
                .maxlen = static_cast<std::size_t>(options_.stream_maxlen)
            };
            auto id = co_await redis_->xadd(key, std::move(fields), trim);
            if (!id)
                co_return std::unexpected{id.error().message()};
            co_return std::move(*id);
        },
        []() {});
```

## Local check

Format only the files being edited. For example, run these from the repository root.

```sh
clang-format -i backend/framework/mq/redis_stream_queue.cpp
clang-format --dry-run --Werror backend/framework/cache/tiered_cache.cppm
```
