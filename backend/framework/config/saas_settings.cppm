module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Strongly-typed YAML configuration sections and fail-closed validators
 *        for object storage (local / S3), enterprise OIDC/SSO, billing payment rails, and MQ.
 */
export module cnetboot.framework.config.saas_settings;

import std;
import cnetmod.json;

export namespace cnetboot::framework::config {

inline constexpr std::string_view storage_section_name{"storage"};
inline constexpr std::string_view oidc_section_name{"oidc"};
inline constexpr std::string_view billing_section_name{"billing"};

struct storage_options
{
    std::string backend{"local"}; ///< "local" or "s3"
    std::string local_root{"data/storage"};
    bool persistent_volume{false};
    std::string s3_endpoint;
    std::string s3_region{"us-east-1"};
    std::string s3_bucket;
    std::string s3_access_key_id;
    std::string s3_secret_access_key;
    bool s3_path_style{true};
};

struct oidc_provider_option
{
    std::string name;
    std::string authorize_url;
    std::string token_url;
    std::string client_id;
    std::string redirect_uri;
    std::string scopes{"openid email profile"};
};

struct oidc_options
{
    std::vector<oidc_provider_option> providers;
};

struct stripe_rail_option
{
    bool enabled{false};
    std::string api_key;
    std::string webhook_secret;
    std::string api_base_url{"https://api.stripe.com/v1"};
    std::int64_t tolerance_seconds{300};
};

struct alipay_rail_option
{
    bool enabled{false};
    std::string app_id;
    std::string merchant_private_key_pem;
    std::string alipay_public_key_pem;
    std::string gateway_url{"https://openapi.alipay.com/gateway.do"};
};

struct wechat_pay_rail_option
{
    bool enabled{false};
    std::string mch_id;
    std::string app_id;
    std::string api_v3_key;
    std::string api_base_url{"https://api.mch.weixin.qq.com/v3"};
};

struct billing_options
{
    stripe_rail_option stripe;
    alipay_rail_option alipay;
    wechat_pay_rail_option wechat_pay;
};

[[nodiscard]] inline auto validate_storage_options(const storage_options& opts)
    -> std::expected<void, std::string>
{
    if (opts.backend == "local")
    {
        if (opts.local_root.empty())
            return std::unexpected{"storage.local_root must not be empty when backend=local"};
        return {};
    }
    if (opts.backend == "s3")
    {
        if (opts.s3_endpoint.empty())
            return std::unexpected{"storage.s3_endpoint is required when backend=s3"};
        if (opts.s3_bucket.empty())
            return std::unexpected{"storage.s3_bucket is required when backend=s3"};
        if (opts.s3_access_key_id.empty())
            return std::unexpected{"storage.s3_access_key_id is required when backend=s3"};
        if (opts.s3_secret_access_key.empty())
            return std::unexpected{"storage.s3_secret_access_key is required when backend=s3"};
        return {};
    }
    return std::unexpected{
        std::format("storage.backend '{}' must be 'local' or 's3'", opts.backend)};
}

[[nodiscard]] inline auto validate_oidc_options(const oidc_options& opts)
    -> std::expected<void, std::string>
{
    std::set<std::string_view> seen;
    for (const auto& p : opts.providers)
    {
        if (p.name.empty())
            return std::unexpected{"oidc.providers[].name must not be empty"};
        if (!seen.insert(p.name).second)
            return std::unexpected{std::format("duplicate OIDC provider name '{}'", p.name)};
        if (p.authorize_url.empty())
            return std::unexpected{std::format("oidc provider '{}' requires authorize_url", p.name)};
        if (p.client_id.empty())
            return std::unexpected{std::format("oidc provider '{}' requires client_id", p.name)};
        if (p.redirect_uri.empty())
            return std::unexpected{std::format("oidc provider '{}' requires redirect_uri", p.name)};
    }
    return {};
}

[[nodiscard]] inline auto validate_billing_options(const billing_options& opts)
    -> std::expected<void, std::string>
{
    if (opts.stripe.enabled)
    {
        if (opts.stripe.api_key.empty() || opts.stripe.webhook_secret.empty())
            return std::unexpected{"billing.stripe requires api_key and webhook_secret when enabled"};
    }
    if (opts.alipay.enabled)
    {
        if (opts.alipay.app_id.empty() || opts.alipay.merchant_private_key_pem.empty() ||
            opts.alipay.alipay_public_key_pem.empty())
        {
            return std::unexpected{
                "billing.alipay requires app_id, merchant_private_key_pem, and alipay_public_key_pem"};
        }
    }
    if (opts.wechat_pay.enabled)
    {
        if (opts.wechat_pay.mch_id.empty() || opts.wechat_pay.app_id.empty())
            return std::unexpected{"billing.wechat_pay requires mch_id and app_id when enabled"};
        if (opts.wechat_pay.api_v3_key.size() != 32)
            return std::unexpected{"billing.wechat_pay.api_v3_key must be exactly 32 bytes"};
    }
    return {};
}

inline constexpr std::string_view mq_section_name{"mq"};

struct mq_options
{
    /// Async/scheduled event transport backend:
    /// - "outbox"       : direct MySQL outbox polling (default, zero external broker)
    /// - "redis_stream" : cnetmod native Redis Streams (XADD/XREADGROUP/XACK)
    /// - "amqp"         : cnetmod native AMQP 0-9-1 / RabbitMQ (requires CNETMOD_ENABLE_AMQP091=ON)
    /// - "amqp10"       : cnetmod native AMQP 1.0 / RabbitMQ 4 / Artemis (requires CNETMOD_ENABLE_AMQP10=ON)
    /// - "kafka"        : cnetmod native Kafka (requires CNETMOD_ENABLE_KAFKA=ON)
    /// - "mqtt"         : cnetmod native MQTT (requires CNETMOD_ENABLE_MQTT=ON)
    std::string backend{"outbox"};
    std::string topic_prefix{"cnetboot"};
    std::string consumer_group{"cnetboot-workers"};
    std::string consumer_name{"node-1"};
    std::int64_t stream_maxlen{10'000};
    std::int64_t claim_idle_ms{60'000};
    std::int64_t stream_block_ms{0};
    std::int64_t batch_size{64};
    std::string broker_url;
    std::string username;
    std::string password;
    std::string vhost{"/"};
};

[[nodiscard]] inline auto validate_mq_options(const mq_options& opts)
    -> std::expected<void, std::string>
{
    if (opts.backend != "outbox" && opts.backend != "redis_stream" &&
        opts.backend != "amqp" && opts.backend != "amqp10" &&
        opts.backend != "kafka" && opts.backend != "mqtt")
    {
        return std::unexpected{std::format(
            "mq.backend '{}' must be one of: outbox, redis_stream, amqp, amqp10, kafka, mqtt",
            opts.backend)};
    }
    if (opts.topic_prefix.empty())
        return std::unexpected{"mq.topic_prefix must not be empty"};
    if (opts.batch_size <= 0 || opts.batch_size > 1000)
        return std::unexpected{"mq.batch_size must be between 1 and 1000"};
    if (opts.backend == "redis_stream")
    {
        if (opts.consumer_group.empty() || opts.consumer_name.empty())
        {
            return std::unexpected{
                "mq.backend=redis_stream requires consumer_group and consumer_name"};
        }
        if (opts.stream_block_ms < 0 || opts.stream_block_ms > 60'000)
            return std::unexpected{"mq.stream_block_ms must be between 0 and 60000"};
        if (opts.claim_idle_ms <= 0)
            return std::unexpected{"mq.claim_idle_ms must be positive"};
        if (opts.stream_maxlen <= 0)
            return std::unexpected{"mq.stream_maxlen must be positive"};
    }
    if (opts.backend == "amqp" || opts.backend == "amqp10" ||
        opts.backend == "kafka" || opts.backend == "mqtt")
    {
        if (opts.broker_url.empty())
        {
            return std::unexpected{std::format(
                "mq.backend={} requires broker_url", opts.backend)};
        }
    }
    return {};
}

} // namespace cnetboot::framework::config

CNETMOD_JSON(cnetboot::framework::config::storage_options,
    CNETMOD_JSON_FIELD(backend),
    CNETMOD_JSON_FIELD(local_root),
    CNETMOD_JSON_FIELD(persistent_volume),
    CNETMOD_JSON_FIELD(s3_endpoint),
    CNETMOD_JSON_FIELD(s3_region),
    CNETMOD_JSON_FIELD(s3_bucket),
    CNETMOD_JSON_FIELD(s3_access_key_id),
    CNETMOD_JSON_FIELD(s3_secret_access_key),
    CNETMOD_JSON_FIELD(s3_path_style))

CNETMOD_JSON(cnetboot::framework::config::oidc_provider_option,
    CNETMOD_JSON_FIELD(name),
    CNETMOD_JSON_FIELD(authorize_url),
    CNETMOD_JSON_FIELD(token_url),
    CNETMOD_JSON_FIELD(client_id),
    CNETMOD_JSON_FIELD(redirect_uri),
    CNETMOD_JSON_FIELD(scopes))

CNETMOD_JSON(cnetboot::framework::config::oidc_options,
    CNETMOD_JSON_FIELD(providers))

CNETMOD_JSON(cnetboot::framework::config::stripe_rail_option,
    CNETMOD_JSON_FIELD(enabled),
    CNETMOD_JSON_FIELD(api_key),
    CNETMOD_JSON_FIELD(webhook_secret),
    CNETMOD_JSON_FIELD(api_base_url),
    CNETMOD_JSON_FIELD(tolerance_seconds))

CNETMOD_JSON(cnetboot::framework::config::alipay_rail_option,
    CNETMOD_JSON_FIELD(enabled),
    CNETMOD_JSON_FIELD(app_id),
    CNETMOD_JSON_FIELD(merchant_private_key_pem),
    CNETMOD_JSON_FIELD(alipay_public_key_pem),
    CNETMOD_JSON_FIELD(gateway_url))

CNETMOD_JSON(cnetboot::framework::config::wechat_pay_rail_option,
    CNETMOD_JSON_FIELD(enabled),
    CNETMOD_JSON_FIELD(mch_id),
    CNETMOD_JSON_FIELD(app_id),
    CNETMOD_JSON_FIELD(api_v3_key),
    CNETMOD_JSON_FIELD(api_base_url))

CNETMOD_JSON(cnetboot::framework::config::billing_options,
    CNETMOD_JSON_FIELD(stripe),
    CNETMOD_JSON_FIELD(alipay),
    CNETMOD_JSON_FIELD(wechat_pay))

CNETMOD_JSON(cnetboot::framework::config::mq_options,
    CNETMOD_JSON_FIELD(backend),
    CNETMOD_JSON_FIELD(topic_prefix),
    CNETMOD_JSON_FIELD(consumer_group),
    CNETMOD_JSON_FIELD(consumer_name),
    CNETMOD_JSON_FIELD(stream_maxlen),
    CNETMOD_JSON_FIELD(claim_idle_ms),
    CNETMOD_JSON_FIELD(stream_block_ms),
    CNETMOD_JSON_FIELD(batch_size),
    CNETMOD_JSON_FIELD(broker_url),
    CNETMOD_JSON_FIELD(username),
    CNETMOD_JSON_FIELD(password),
    CNETMOD_JSON_FIELD(vhost))
