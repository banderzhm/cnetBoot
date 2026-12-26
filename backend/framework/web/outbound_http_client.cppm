export module cnetboot.framework.web.outbound_http_client;

import std;
import cnetmod.coro.task;
import cnetmod.io.io_context;

export namespace cnetboot::framework::web {

struct outbound_http_options
{
    std::chrono::milliseconds connect_timeout{5000};
    std::chrono::milliseconds request_timeout{15000};
    std::uint32_t default_max_retries{1};
    std::size_t max_idle_per_loop{64};
    bool block_private_networks{true};
    bool verify_peer{true};
    std::string user_agent{"cnetBoot/1.0"};
};

struct outbound_http_request
{
    std::string method{"GET"};
    std::string url;
    std::map<std::string, std::string, std::less<>> headers;
    std::string body;
    std::string traceparent;
    bool allow_private_network{false};
    std::optional<std::uint32_t> max_retries;
};

struct outbound_http_response
{
    int status_code{0};
    std::map<std::string, std::string, std::less<>> headers;
    std::string body;
};

using outbound_http_override = std::function<
    cnetmod::task<std::expected<outbound_http_response, std::string>>(
        const outbound_http_request&)>;

/// Validates an outbound HTTP(S) URL and blocks SSRF targets (loopback, RFC1918,
/// cloud metadata 169.254.x.x, IPv6 ULA/link-local, non-HTTP schemes) unless
/// allow_private_network is explicitly enabled for trusted internal endpoints.
[[nodiscard]] auto validate_outbound_url(std::string_view url,
    bool allow_private_network = false) -> std::expected<void, std::string>;

/// Unified outbound HTTP/HTTPS client built on cnetmod's native async HTTP client.
/// Powers S3/MinIO, signed webhooks, payment rails (Stripe/Alipay/WeChat Pay),
/// and OIDC JWKS discovery through one shared SSRF-guarded, retryable primitive.
class outbound_http_client
{
public:
    explicit outbound_http_client(cnetmod::io_context* fallback_io = nullptr,
        outbound_http_options options = {},
        outbound_http_override override_transport = {}) noexcept;

    [[nodiscard]] auto send(const outbound_http_request& request) const
        -> cnetmod::task<std::expected<outbound_http_response, std::string>>;

    [[nodiscard]] auto options() const noexcept -> const outbound_http_options&
    {
        return options_;
    }

    [[nodiscard]] auto idle_connections() const noexcept -> std::size_t;
    void clear_pools() noexcept;

private:
    struct pool_registry;

    std::uint64_t instance_id_{0};
    cnetmod::io_context* fallback_io_{nullptr};
    outbound_http_options options_;
    outbound_http_override override_transport_;
    std::shared_ptr<pool_registry> pools_;
};

} // namespace cnetboot::framework::web
