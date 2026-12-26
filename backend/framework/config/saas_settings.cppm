/**
 * @brief Strongly-typed YAML configuration sections and fail-closed validators
 *        for object storage (local / S3), enterprise OIDC/SSO, and billing payment rails.
 */
export module cnetboot.framework.config.saas_settings;

import std;

export namespace cnetboot::framework::config {

inline constexpr std::string_view storage_section_name{"storage"};
inline constexpr std::string_view oidc_section_name{"oidc"};
inline constexpr std::string_view billing_section_name{"billing"};

struct storage_options
{
    std::string backend{"local"}; ///< "local" or "s3"
    std::string local_root{"data/storage"};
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

} // namespace cnetboot::framework::config
