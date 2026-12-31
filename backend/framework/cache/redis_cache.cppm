module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.framework.cache.redis_cache;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.redis;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::cache {

struct redis_json_codec
{
    template <class T>
    static auto encode(const T& value) -> std::expected<std::string, std::error_code>
    {
        auto encoded = cnetmod::json::write(value);
        if (!encoded)
            return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
        return std::move(*encoded);
    }

    template <class T>
    static auto decode(std::string_view text) -> std::expected<T, std::error_code>
    {
        auto value = cnetmod::json::parse<T>(text);
        if (!value)
            return std::unexpected{std::make_error_code(std::errc::illegal_byte_sequence)};
        return std::move(*value);
    }
};

/// Application cache only. Session and lease records keep their own wire formats.
class redis_cache
{
    std::shared_ptr<cnetmod::redis::redis_template> redis_;

public:
    explicit redis_cache(std::shared_ptr<cnetmod::redis::redis_template> redis)
        : redis_{std::move(redis)}
    {
        if (!redis_)
            throw std::invalid_argument{"redis_cache requires a Redis template"};
    }

    class tenant_cache
    {
        std::shared_ptr<cnetmod::redis::redis_template> redis_;
        saas::tenant_scope scope_;
        friend class redis_cache;

        tenant_cache(std::shared_ptr<cnetmod::redis::redis_template> redis, saas::tenant_scope scope)
            : redis_{std::move(redis)},
              scope_{std::move(scope)}
        {}

        auto scoped(std::string_view key) const -> std::string
        {
            return scope_.scoped_key(std::format("cache:{}", key));
        }

    public:
        template <class T, class Codec = redis_json_codec>
        auto get(std::string_view key) const
            -> cnetmod::task<std::expected<std::optional<T>, std::error_code>>
        {
            co_return co_await redis_->get_as<T, Codec>(scoped(key));
        }

        template <class T, class Codec = redis_json_codec>
        auto set(std::string_view key, const T& value, std::chrono::seconds ttl) const
            -> cnetmod::task<std::expected<void, std::error_code>>
        {
            if (ttl.count() <= 0)
                co_return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            co_return co_await redis_->set_as<T, Codec>(scoped(key), value, ttl);
        }

        auto invalidate(std::string_view key) const -> cnetmod::task<std::expected<void, std::error_code>>
        {
            auto removed = co_await redis_->del(scoped(key));
            if (!removed)
                co_return std::unexpected{removed.error()};
            co_return {};
        }

        /// Loader returns expected<optional<T>, error_code>. Only a true miss invokes it.
        template <class T, class Codec = redis_json_codec, class Loader>
        auto get_or_load(std::string_view key, std::chrono::seconds ttl, Loader loader) const
            -> cnetmod::task<std::expected<std::optional<T>, std::error_code>>
        {
            if (ttl.count() <= 0)
                co_return std::unexpected{std::make_error_code(std::errc::invalid_argument)};
            auto existing = co_await get<T, Codec>(key);
            if (!existing || existing->has_value())
                co_return existing;
            auto loaded = co_await loader();
            if (!loaded || !loaded->has_value())
                co_return loaded;
            if (auto written = co_await set<T, Codec>(key, **loaded, ttl); !written)
                co_return std::unexpected{written.error()};
            co_return loaded;
        }
    };

    [[nodiscard]] auto for_tenant(saas::tenant_scope scope) const -> tenant_cache
    {
        return tenant_cache{redis_, std::move(scope)};
    }
};

} // namespace cnetboot::framework::cache
