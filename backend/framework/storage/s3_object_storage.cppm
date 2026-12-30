
export module cnetboot.framework.storage.s3_object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.object_storage;

export namespace cnetboot::framework::storage {


struct s3_http_request
{
    std::string method;
    std::string url;
    std::map<std::string, std::string, std::less<>> headers;
    std::vector<std::byte> body;
};


struct s3_http_response
{
    int status_code{200};
    std::vector<std::byte> body;
};


using s3_http_transport = std::function<
    cnetmod::task<std::expected<s3_http_response, std::string>>(const s3_http_request&)>;


struct s3_storage_config
{
    std::string endpoint{"https://s3.amazonaws.com"}; ///< Works with S3, R2, MinIO, Aliyun OSS.
    std::string region{"us-east-1"};
    std::string bucket;
    std::string access_key_id;
    std::string secret_access_key;
    bool path_style{true};
};


/// Signs an S3/OSS HTTP request with real AWS Signature Version 4 (HMAC-SHA256).
[[nodiscard]] auto sign_aws_sigv4(const s3_storage_config& config,
    std::string_view method, std::string_view canonical_uri,
    std::span<const std::byte> payload, std::string_view amz_date_iso8601)
    -> std::map<std::string, std::string, std::less<>>;


class s3_object_storage final : public object_storage
{
public:
    [[nodiscard]] auto durable() const noexcept -> bool override { return true; }
    s3_object_storage(s3_storage_config config, s3_http_transport transport);

    [[nodiscard]] auto put(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key, std::span<const std::byte> data,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<std::expected<stored_object,
            cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto get(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<std::vector<std::byte>,
            cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto remove(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<void,
            cnetboot::framework::error::error_code>> override;

private:
    [[nodiscard]] auto object_uri(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key) const
        -> std::expected<std::string, cnetboot::framework::error::error_code>;

    s3_storage_config config_;
    s3_http_transport transport_;
};

} // namespace cnetboot::framework::storage
