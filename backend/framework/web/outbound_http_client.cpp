module cnetboot.framework.web.outbound_http_client;

import std;
import cnetmod.coro.task;
import cnetmod.io.io_context;
import cnetmod.protocol.http;

namespace cnetboot::framework::web {
namespace {

[[nodiscard]] auto to_lower_ascii(std::string_view sv) -> std::string
{
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv)
    {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] auto parse_ipv4(std::string_view host)
    -> std::optional<std::array<std::uint8_t, 4>>
{
    std::array<std::uint8_t, 4> octets{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto dot = host.find('.', start);
        if ((i < 3 && dot == std::string_view::npos) ||
            (i == 3 && dot != std::string_view::npos))
        {
            return std::nullopt;
        }
        const auto part = (dot == std::string_view::npos)
            ? host.substr(start)
            : host.substr(start, dot - start);
        if (part.empty() || part.size() > 3)
            return std::nullopt;
        unsigned value = 0;
        const auto [ptr, ec] = std::from_chars(
            part.data(), part.data() + part.size(), value);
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
    if (host_lower == "localhost" || host_lower.ends_with(".localhost") ||
        host_lower.ends_with(".local") || host_lower.ends_with(".internal"))
    {
        return true;
    }
    if (host_lower.front() == '[' && host_lower.back() == ']')
    {
        const auto inner = host_lower.substr(1, host_lower.size() - 2);
        if (inner == "::1" || inner == "::" || inner.starts_with("fe80:") ||
            inner.starts_with("fc") || inner.starts_with("fd") ||
            inner.starts_with("::ffff:127.") || inner.starts_with("::ffff:10.") ||
            inner.starts_with("::ffff:169.254.") || inner.starts_with("::ffff:192.168."))
        {
            return true;
        }
        return false;
    }
    if (const auto ip = parse_ipv4(host_lower))
        return is_private_ipv4(*ip);
    return false;
}

[[nodiscard]] auto parse_http_method(std::string_view method) noexcept
    -> std::optional<cnetmod::http::http_method>
{
    using cnetmod::http::http_method;
    if (method == "GET") return http_method::GET;
    if (method == "POST") return http_method::POST;
    if (method == "PUT") return http_method::PUT;
    if (method == "DELETE") return http_method::DELETE_;
    if (method == "PATCH") return http_method::PATCH;
    if (method == "HEAD") return http_method::HEAD;
    if (method == "OPTIONS") return http_method::OPTIONS;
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

    auto authority = url.substr(scheme_end + 3);
    if (const auto slash = authority.find_first_of("/?#"); slash != std::string_view::npos)
        authority = authority.substr(0, slash);
    if (authority.empty())
        return std::unexpected{"outbound url host is empty"};
    if (authority.find('@') != std::string_view::npos)
        return std::unexpected{"outbound url userinfo credentials are not permitted"};

    std::string_view host = authority;
    if (host.front() == '[')
    {
        const auto close = host.find(']');
        if (close == std::string_view::npos)
            return std::unexpected{"outbound url has malformed IPv6 host"};
        host = host.substr(0, close + 1);
    }
    else if (const auto colon = host.rfind(':'); colon != std::string_view::npos)
    {
        host = host.substr(0, colon);
    }

    const auto host_lower = to_lower_ascii(host);
    if (host_lower.empty())
        return std::unexpected{"outbound url host is empty"};

    if (!allow_private_network && is_private_host(host_lower))
    {
        return std::unexpected{
            std::format("outbound url host '{}' is blocked by SSRF private-network guard",
                host_lower)};
    }
    return {};
}

outbound_http_client::outbound_http_client(cnetmod::io_context* fallback_io,
    outbound_http_options options,
    outbound_http_override override_transport) noexcept
    : fallback_io_{fallback_io},
      options_{std::move(options)},
      override_transport_{std::move(override_transport)}
{
}

auto outbound_http_client::send(const outbound_http_request& request) const
    -> cnetmod::task<std::expected<outbound_http_response, std::string>>
{
    const bool allow_private =
        request.allow_private_network || !options_.block_private_networks;
    if (const auto valid = validate_outbound_url(request.url, allow_private); !valid)
        co_return std::unexpected{valid.error()};

    const auto method = parse_http_method(request.method);
    if (!method)
        co_return std::unexpected{std::format("unsupported HTTP method '{}'", request.method)};

    outbound_http_request effective = request;
    if (!effective.traceparent.empty() && !effective.headers.contains("traceparent"))
        effective.headers["traceparent"] = effective.traceparent;

    const std::uint32_t retries =
        effective.max_retries.value_or(options_.default_max_retries);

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

    auto* io = cnetmod::io_context::current();
    if (!io)
        io = fallback_io_;
    if (!io)
        co_return std::unexpected{"no active cnetmod::io_context for outbound HTTP request"};

    cnetmod::http::client_options opts;
    opts.connect_timeout = options_.connect_timeout;
    opts.request_timeout = options_.request_timeout;
    opts.verify_peer = options_.verify_peer;
    opts.user_agent = options_.user_agent;
    opts.follow_redirects = false; // Prevent SSRF redirect bypasses
    opts.enable_cookies = false;

    std::string last_error;
    for (std::uint32_t attempt = 0; attempt <= retries; ++attempt)
    {
        cnetmod::http::client client(*io, opts);
        cnetmod::http::request http_req(*method, effective.url);
        for (const auto& [k, v] : effective.headers)
            http_req.set_header(k, v);
        if (!effective.body.empty())
            http_req.set_body(effective.body);

        auto resp = co_await client.send(http_req);
        if (!resp)
        {
            last_error = resp.error().message();
            continue;
        }

        outbound_http_response out;
        out.status_code = resp->status_code();
        out.body = resp->body();
        if (!is_retryable_status(out.status_code) || attempt == retries)
            co_return out;
        last_error = std::format("HTTP {}", out.status_code);
    }

    co_return std::unexpected{last_error};
}

} // namespace cnetboot::framework::web
