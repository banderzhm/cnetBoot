module cnetboot.framework.web.outbound_http_client;

import std;
import cnetmod.coro.mutex;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetmod.io.io_context;
import cnetmod.protocol.http;
import cnetmod.protocol.http.client.pool;

namespace cnetboot::framework::web {

struct alignas(64) padded_idle_counter
{
    std::atomic<std::size_t> value{0};
};

struct outbound_http_client::pool_registry
{
    std::atomic<std::uint64_t> clear_epoch{0};

    // Cold-path list of cache-line-padded per-thread idle counters (registered once per worker).
    concurrency::published_state<std::vector<std::shared_ptr<padded_idle_counter>>> counters;

    struct fallback_state
    {
        cnetmod::async_mutex gate;
        std::unique_ptr<cnetmod::http::client_pool> pool;
        std::atomic_size_t idle{};
    };
    std::shared_ptr<fallback_state> fallback;
};

namespace {

std::atomic<std::uint64_t> g_next_client_instance_id{1};

struct tls_pool_entry
{
    std::weak_ptr<void> owner;
    std::shared_ptr<padded_idle_counter> idle_counter;
    std::unique_ptr<cnetmod::http::client_pool> pool;
    std::uint64_t epoch{0};
};

using tls_pool_key = std::pair<std::uint64_t, cnetmod::io_context*>;

[[nodiscard]] auto thread_local_pools() -> std::map<tls_pool_key, tls_pool_entry>&
{
    thread_local std::map<tls_pool_key, tls_pool_entry> pools;
    return pools;
}

[[nodiscard]] auto build_client_options(const outbound_http_options& options)
    -> cnetmod::http::client_options
{
    cnetmod::http::client_options opts;
    opts.connect_timeout = options.connect_timeout;
    opts.request_timeout = options.request_timeout;
    opts.verify_peer = options.verify_peer;
    opts.user_agent = options.user_agent;
    opts.keep_alive = true;
    opts.follow_redirects = false; // Prevent SSRF redirect bypasses
    opts.enable_cookies = false;
    return opts;
}

[[nodiscard]] auto to_lower_ascii(std::string_view sv) -> std::string
{
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv)
    {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] auto parse_ipv4(std::string_view host) -> std::optional<std::array<std::uint8_t, 4>>
{
    std::array<std::uint8_t, 4> octets{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto dot = host.find('.', start);
        if ((i < 3 && dot == std::string_view::npos) || (i == 3 && dot != std::string_view::npos))
        {
            return std::nullopt;
        }
        const auto part = (dot == std::string_view::npos) ? host.substr(start)
                                                          : host.substr(start, dot - start);
        if (part.empty() || part.size() > 3)
            return std::nullopt;
        unsigned value = 0;
        const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (ec != std::errc{} || ptr != part.data() + part.size() || value > 255)
            return std::nullopt;
        octets[i] = static_cast<std::uint8_t>(value);
        start = dot + 1;
    }
    return octets;
}

[[nodiscard]] auto is_private_ipv4(const std::array<std::uint8_t, 4>& ip) noexcept -> bool
{
    const auto a = ip[0];
    const auto b = ip[1];
    if (a == 0 || a == 10 || a == 127)
        return true;
    if (a == 169 && b == 254)
        return true; // Link-local & cloud metadata (169.254.169.254)
    if (a == 172 && b >= 16 && b <= 31)
        return true;
    if (a == 192 && b == 168)
        return true;
    if (a == 100 && b >= 64 && b <= 127)
        return true; // CGNAT (RFC 6598)
    return false;
}

[[nodiscard]] auto is_private_host(std::string_view host_lower) noexcept -> bool
{
    if (host_lower.empty())
        return true;
    if (host_lower == "localhost" || host_lower.ends_with(".localhost") || host_lower.ends_with(".local") ||
        host_lower.ends_with(".internal"))
    {
        return true;
    }
    if (host_lower.front() == '[' && host_lower.back() == ']')
    {
        const auto inner = host_lower.substr(1, host_lower.size() - 2);
        if (inner == "::1" || inner == "::" || inner.starts_with("fe80:") || inner.starts_with("fc") ||
            inner.starts_with("fd") || inner.starts_with("::ffff:127.") ||
            inner.starts_with("::ffff:10.") || inner.starts_with("::ffff:169.254.") ||
            inner.starts_with("::ffff:192.168."))
        {
            return true;
        }
        return false;
    }
    if (const auto ip = parse_ipv4(host_lower))
        return is_private_ipv4(*ip);
    return false;
}

struct parsed_endpoint
{
    std::string host;
    std::uint16_t port{80};
    bool tls{false};
};

[[nodiscard]] auto parse_and_validate_url(std::string_view url, bool allow_private_network)
    -> std::expected<parsed_endpoint, std::string>
{
    if (url.empty())
        return std::unexpected{"outbound url is empty"};

    for (const char ch : url)
    {
        if (static_cast<unsigned char>(ch) <= 0x20 || ch == 0x7f)
            return std::unexpected{"outbound url contains whitespace or control characters"};
    }

    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos)
        return std::unexpected{"outbound url must include http:// or https:// scheme"};

    const auto scheme = to_lower_ascii(url.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https")
        return std::unexpected{"outbound url scheme must be http or https"};
    const bool tls = (scheme == "https");

    auto authority = url.substr(scheme_end + 3);
    if (const auto slash = authority.find_first_of("/?#"); slash != std::string_view::npos)
        authority = authority.substr(0, slash);
    if (authority.empty())
        return std::unexpected{"outbound url host is empty"};
    if (authority.find('@') != std::string_view::npos)
        return std::unexpected{"outbound url userinfo credentials are not permitted"};

    std::string_view host = authority;
    std::uint16_t port = tls ? 443 : 80;
    if (host.front() == '[')
    {
        const auto close = host.find(']');
        if (close == std::string_view::npos)
            return std::unexpected{"outbound url has malformed IPv6 host"};
        if (close + 1 < authority.size())
        {
            if (authority[close + 1] != ':')
                return std::unexpected{"outbound url has invalid port separator"};
            const auto port_sv = authority.substr(close + 2);
            unsigned parsed_port = 0;
            const auto [ptr, ec] = std::from_chars(
                port_sv.data(),
                port_sv.data() + port_sv.size(),
                parsed_port);
            if (ec != std::errc{} || ptr != port_sv.data() + port_sv.size() || parsed_port == 0 ||
                parsed_port > 65535)
            {
                return std::unexpected{"outbound url port is invalid"};
            }
            port = static_cast<std::uint16_t>(parsed_port);
        }
        host = authority.substr(0, close + 1);
    }
    else if (const auto colon = host.rfind(':'); colon != std::string_view::npos)
    {
        const auto port_sv = authority.substr(colon + 1);
        unsigned parsed_port = 0;
        const auto [ptr, ec] = std::from_chars(
            port_sv.data(),
            port_sv.data() + port_sv.size(),
            parsed_port);
        if (ec != std::errc{} || ptr != port_sv.data() + port_sv.size() || parsed_port == 0 ||
            parsed_port > 65535)
        {
            return std::unexpected{"outbound url port is invalid"};
        }
        port = static_cast<std::uint16_t>(parsed_port);
        host = authority.substr(0, colon);
    }

    const auto host_lower = to_lower_ascii(host);
    if (host_lower.empty())
        return std::unexpected{"outbound url host is empty"};

    if (!allow_private_network && is_private_host(host_lower))
    {
        return std::unexpected{
            std::format("outbound url host '{}' is blocked by SSRF private-network guard", host_lower)
        };
    }
    return parsed_endpoint{.host = host_lower, .port = port, .tls = tls};
}

[[nodiscard]] auto parse_http_method(std::string_view method) noexcept
    -> std::optional<cnetmod::http::http_method>
{
    using cnetmod::http::http_method;
    if (method == "GET")
        return http_method::GET;
    if (method == "POST")
        return http_method::POST;
    if (method == "PUT")
        return http_method::PUT;
    if (method == "DELETE")
        return http_method::DELETE_;
    if (method == "PATCH")
        return http_method::PATCH;
    if (method == "HEAD")
        return http_method::HEAD;
    if (method == "OPTIONS")
        return http_method::OPTIONS;
    return std::nullopt;
}

[[nodiscard]] auto is_retryable_status(int status) noexcept -> bool
{
    return status == 429 || status == 502 || status == 503 || status == 504;
}

} // namespace

auto validate_outbound_url(std::string_view url, bool allow_private_network)
    -> std::expected<void, std::string>
{
    if (const auto parsed = parse_and_validate_url(url, allow_private_network); !parsed)
        return std::unexpected{parsed.error()};
    return {};
}

outbound_http_client::outbound_http_client(
    cnetmod::io_context* fallback_io,
    outbound_http_options options,
    outbound_http_override override_transport) noexcept
    : instance_id_{g_next_client_instance_id.fetch_add(1, std::memory_order_relaxed)},
      fallback_io_{fallback_io},
      options_{std::move(options)},
      override_transport_{std::move(override_transport)},
      pools_{std::make_shared<pool_registry>()}
{}

auto outbound_http_client::idle_connections() const noexcept -> std::size_t
{
    if (!pools_)
        return 0;
    std::size_t total = 0;
    {
        auto counters = pools_->counters.read();
        for (const auto& counter : *counters)
        {
            if (counter)
                total += counter->value.load(std::memory_order_relaxed);
        }
    }
    if (auto fallback = std::atomic_load(&pools_->fallback))
        total += fallback->idle.load(std::memory_order_relaxed);
    return total;
}

void outbound_http_client::clear_pools() noexcept
{
    if (!pools_)
        return;
    pools_->clear_epoch.fetch_add(1, std::memory_order_release);
    {
        auto counters = pools_->counters.read();
        for (const auto& counter : *counters)
        {
            if (counter)
                counter->value.store(0, std::memory_order_relaxed);
        }
    }
    std::atomic_store(&pools_->fallback, std::shared_ptr<pool_registry::fallback_state>{});
}

auto outbound_http_client::send(const outbound_http_request& request) const
    -> cnetmod::task<std::expected<outbound_http_response, std::string>>
{
    const bool allow_private = request.allow_private_network || !options_.block_private_networks;
    const auto endpoint = parse_and_validate_url(request.url, allow_private);
    if (!endpoint)
        co_return std::unexpected{endpoint.error()};

    const auto method = parse_http_method(request.method);
    if (!method)
        co_return std::unexpected{std::format("unsupported HTTP method '{}'", request.method)};

    outbound_http_request effective = request;
    if (!effective.traceparent.empty() && !effective.headers.contains("traceparent"))
        effective.headers["traceparent"] = effective.traceparent;

    const std::uint32_t retries = effective.max_retries.value_or(options_.default_max_retries);

    if (override_transport_)
    {
        std::string last_error;
        for (std::uint32_t attempt = 0; attempt <= retries; ++attempt)
        {
            auto res = co_await override_transport_(effective);
            if (res && (!is_retryable_status(res->status_code) || attempt == retries))
                co_return res;
            last_error = res ? std::format("HTTP {}", res->status_code) : res.error();
        }
        co_return std::unexpected{last_error};
    }

    auto* current_io = cnetmod::io_context::current();
    auto* io = current_io ? current_io : fallback_io_;
    if (!io)
        co_return std::unexpected{"no active cnetmod::io_context for outbound HTTP request"};

    const cnetmod::http::client_pool_key pool_key{
        .host = endpoint->host,
        .port = endpoint->port,
        .tls = endpoint->tls,
    };

    // Lock-free thread-local pool on active io_context worker threads;
    // coroutine-guarded fallback pool only when invoked off an event-loop thread.
    const bool use_tls_pool = (current_io != nullptr);

    auto get_tls_entry = [&]() -> tls_pool_entry& {
        auto& tls_map = thread_local_pools();
        const auto current_epoch = pools_->clear_epoch.load(std::memory_order_acquire);
        auto& entry = tls_map[tls_pool_key{instance_id_, io}];
        if (!entry.pool || entry.owner.expired() || entry.epoch != current_epoch)
        {
            if (entry.pool)
                entry.pool->clear();
            entry.owner = pools_;
            entry.epoch = current_epoch;
            entry.pool = std::make_unique<cnetmod::http::client_pool>(
                *io,
                build_client_options(options_),
                options_.max_idle_per_loop);
            if (!entry.idle_counter)
            {
                entry.idle_counter = std::make_shared<padded_idle_counter>();
                pools_->counters.update([&](auto& next) { next.push_back(entry.idle_counter); });
            }
            entry.idle_counter->value.store(0, std::memory_order_relaxed);
        }
        return entry;
    };

    std::shared_ptr<pool_registry::fallback_state> fallback;
    if (!use_tls_pool)
    {
        fallback = std::atomic_load(&pools_->fallback);
        if (!fallback)
        {
            auto fresh = std::make_shared<pool_registry::fallback_state>();
            fresh->pool = std::make_unique<cnetmod::http::client_pool>(
                *io,
                build_client_options(options_),
                options_.max_idle_per_loop);
            if (std::atomic_compare_exchange_strong(&pools_->fallback, &fallback, fresh))
                fallback = std::move(fresh);
        }
    }

    std::string last_error;
    for (std::uint32_t attempt = 0; attempt <= retries; ++attempt)
    {
        std::unique_ptr<cnetmod::http::client> client;
        if (fallback)
        {
            co_await fallback->gate.lock();
            cnetmod::async_lock_guard access{fallback->gate, std::adopt_lock};
            client = fallback->pool->acquire(pool_key);
            fallback->idle.store(fallback->pool->idle_count(), std::memory_order_relaxed);
        }
        else
        {
            auto& entry = get_tls_entry();
            client = entry.pool->acquire(pool_key);
            entry.idle_counter->value.store(entry.pool->idle_count(), std::memory_order_relaxed);
        }
        cnetmod::http::request http_req(*method, effective.url);
        for (const auto& [k, v] : effective.headers)
            http_req.set_header(k, v);
        if (!effective.body.empty())
            http_req.set_body(effective.body);

        auto resp = co_await client->send(http_req);
        if (!resp)
        {
            last_error = resp.error().message();
            // Do not recycle broken transport sockets back into the pool.
            continue;
        }

        outbound_http_response out;
        out.status_code = resp->status_code();
        out.body = resp->body();
        if (fallback)
        {
            co_await fallback->gate.lock();
            cnetmod::async_lock_guard access{fallback->gate, std::adopt_lock};
            fallback->pool->release(pool_key, std::move(client));
            fallback->idle.store(fallback->pool->idle_count(), std::memory_order_relaxed);
        }
        else
        {
            auto& entry = get_tls_entry();
            entry.pool->release(pool_key, std::move(client));
            entry.idle_counter->value.store(entry.pool->idle_count(), std::memory_order_relaxed);
        }

        if (!is_retryable_status(out.status_code) || attempt == retries)
            co_return out;
        last_error = std::format("HTTP {}", out.status_code);
    }

    co_return std::unexpected{last_error};
}

} // namespace cnetboot::framework::web
