
module;

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

module cnetboot.framework.storage.s3_object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.object_storage;

namespace cnetboot::framework::storage {
namespace {

using error_code = cnetboot::framework::error::error_code;

[[nodiscard]] auto to_hex(std::span<const std::uint8_t> bytes) -> std::string
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto b : bytes)
    {
        out.push_back(digits[b >> 4u]);
        out.push_back(digits[b & 0x0Fu]);
    }
    return out;
}

[[nodiscard]] auto sha256_hex(std::span<const std::byte> data) -> std::string
{
    std::array<std::uint8_t, 32> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest.data());
    return to_hex(digest);
}

[[nodiscard]] auto sha256_hex(std::string_view text) -> std::string
{
    return sha256_hex(std::as_bytes(std::span{text}));
}

[[nodiscard]] auto hmac_raw(std::span<const std::uint8_t> key, std::string_view data)
    -> std::array<std::uint8_t, 32>
{
    std::array<std::uint8_t, 32> mac{};
    unsigned int mac_len = 0;
    HMAC(EVP_sha256(),
        key.data(), static_cast<int>(key.size()),
        reinterpret_cast<const unsigned char*>(data.data()), data.size(),
        mac.data(), &mac_len);
    return mac;
}

[[nodiscard]] auto hmac_raw(std::string_view key, std::string_view data)
    -> std::array<std::uint8_t, 32>
{
    return hmac_raw(std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(key.data()), key.size()}, data);
}

[[nodiscard]] auto extract_host(std::string_view endpoint) -> std::string
{
    if (const auto pos = endpoint.find("://"); pos != std::string_view::npos)
        endpoint.remove_prefix(pos + 3);
    if (const auto slash = endpoint.find('/'); slash != std::string_view::npos)
        endpoint = endpoint.substr(0, slash);
    return std::string{endpoint};
}

[[nodiscard]] auto current_amz_date() -> std::string
{
    const auto now = std::chrono::system_clock::now();
    return std::format("{:%Y%m%dT%H%M%SZ}",
        std::chrono::floor<std::chrono::seconds>(now));
}

[[nodiscard]] auto is_safe_key(std::string_view key) noexcept -> bool
{
    return !key.empty() && key.front() != '/' && key.front() != '\\' &&
        !key.contains("..") && !key.contains('\\') && !key.contains('\0');
}

} // namespace

auto sign_aws_sigv4(const s3_storage_config& config,
    std::string_view method, std::string_view canonical_uri,
    std::span<const std::byte> payload, std::string_view amz_date_iso8601)
    -> std::map<std::string, std::string, std::less<>>
{
    const auto date_stamp = amz_date_iso8601.substr(0, std::min<std::size_t>(8, amz_date_iso8601.size()));
    const auto host = extract_host(config.endpoint);
    const auto payload_hash = sha256_hex(payload);

    const auto canonical_headers = std::format(
        "host:{}\nx-amz-content-sha256:{}\nx-amz-date:{}\n",
        host, payload_hash, amz_date_iso8601);
    constexpr std::string_view signed_headers = "host;x-amz-content-sha256;x-amz-date";

    const auto canonical_request = std::format("{}\n{}\n\n{}\n{}\n{}",
        method, canonical_uri, canonical_headers, signed_headers, payload_hash);

    const auto credential_scope = std::format("{}/{}/s3/aws4_request",
        date_stamp, config.region);
    const auto string_to_sign = std::format("AWS4-HMAC-SHA256\n{}\n{}\n{}",
        amz_date_iso8601, credential_scope, sha256_hex(canonical_request));

    const auto k_date = hmac_raw(std::format("AWS4{}", config.secret_access_key), date_stamp);
    const auto k_region = hmac_raw(k_date, config.region);
    const auto k_service = hmac_raw(k_region, "s3");
    const auto k_signing = hmac_raw(k_service, "aws4_request");
    const auto signature = to_hex(hmac_raw(k_signing, string_to_sign));

    const auto auth = std::format(
        "AWS4-HMAC-SHA256 Credential={}/{}, SignedHeaders={}, Signature={}",
        config.access_key_id, credential_scope, signed_headers, signature);

    return {
        {"Host", host},
        {"x-amz-date", std::string{amz_date_iso8601}},
        {"x-amz-content-sha256", payload_hash},
        {"Authorization", auth},
    };
}

s3_object_storage::s3_object_storage(s3_storage_config config,
    s3_http_transport transport)
    : config_{std::move(config)},
      transport_{std::move(transport)}
{
}

auto s3_object_storage::object_uri(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) const -> std::expected<std::string, error_code>
{
    if (!is_safe_key(key) || config_.bucket.empty())
        return std::unexpected{error_code::request_invalid_argument};
    if (config_.path_style)
        return std::format("/{}/{}/{}", config_.bucket, scope.tenant_id(), key);
    return std::format("/{}/{}", scope.tenant_id(), key);
}

auto s3_object_storage::put(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key, std::span<const std::byte> data, std::string content_type)
    -> cnetmod::task<std::expected<stored_object, error_code>>
{
    const auto uri = object_uri(scope, key);
    if (!uri)
        co_return std::unexpected{uri.error()};
    if (!transport_)
        co_return std::unexpected{error_code::upstream_unavailable};

    auto headers = sign_aws_sigv4(config_, "PUT", *uri, data, current_amz_date());
    headers["Content-Type"] = content_type;

    s3_http_request req{
        .method = "PUT",
        .url = std::format("{}{}", config_.endpoint, *uri),
        .headers = std::move(headers),
        .body = std::vector<std::byte>(data.begin(), data.end()),
    };
    const auto resp = co_await transport_(req);
    if (!resp || resp->status_code < 200 || resp->status_code >= 300)
        co_return std::unexpected{error_code::upstream_unavailable};

    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = std::move(content_type),
        .size_bytes = data.size(),
    };
}

auto s3_object_storage::get(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key)
    -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>>
{
    const auto uri = object_uri(scope, key);
    if (!uri)
        co_return std::unexpected{uri.error()};
    if (!transport_)
        co_return std::unexpected{error_code::upstream_unavailable};

    auto headers = sign_aws_sigv4(config_, "GET", *uri, {}, current_amz_date());
    s3_http_request req{
        .method = "GET",
        .url = std::format("{}{}", config_.endpoint, *uri),
        .headers = std::move(headers),
    };
    const auto resp = co_await transport_(req);
    if (!resp)
        co_return std::unexpected{error_code::upstream_unavailable};
    if (resp->status_code == 404)
        co_return std::unexpected{error_code::request_not_found};
    if (resp->status_code < 200 || resp->status_code >= 300)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return resp->body;
}

auto s3_object_storage::remove(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) -> cnetmod::task<std::expected<void, error_code>>
{
    const auto uri = object_uri(scope, key);
    if (!uri)
        co_return std::unexpected{uri.error()};
    if (!transport_)
        co_return std::unexpected{error_code::upstream_unavailable};

    auto headers = sign_aws_sigv4(config_, "DELETE", *uri, {}, current_amz_date());
    s3_http_request req{
        .method = "DELETE",
        .url = std::format("{}{}", config_.endpoint, *uri),
        .headers = std::move(headers),
    };
    const auto resp = co_await transport_(req);
    if (!resp || (resp->status_code != 200 && resp->status_code != 204 && resp->status_code != 404))
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return {};
}

} // namespace cnetboot::framework::storage
