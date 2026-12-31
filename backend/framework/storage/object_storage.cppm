
export module cnetboot.framework.storage.object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::storage {

// Bytes remain valid until the next pull. Empty means EOF, errors abort publication.
using upload_source = std::function<
    cnetmod::task<std::expected<std::span<const std::byte>, cnetboot::framework::error::error_code>>()>;

struct stored_object
{
    std::string tenant_id;
    std::string key;
    std::string content_type;
    std::uint64_t size_bytes{};
};

struct multipart_upload_info
{
    std::string upload_id;
    std::string tenant_id;
    std::string key;
    std::string content_type;
};

struct multipart_part_info
{
    std::uint32_t part_number{};
    std::uint64_t size_bytes{};
    std::string etag;
};

class object_storage
{
public:
    virtual ~object_storage() = default;
    [[nodiscard]] virtual auto durable() const noexcept -> bool
    {
        return false;
    }

    [[nodiscard]] virtual auto put(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::span<const std::byte> data,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto put_stream(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        upload_source next,
        std::size_t limit,
        std::string content_type)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto get(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<std::vector<std::byte>, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto remove(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto stat(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto get_range(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::uint64_t offset,
        std::uint64_t length)
        -> cnetmod::task<std::expected<std::vector<std::byte>, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto init_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<std::expected<multipart_upload_info, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto upload_part(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id,
        std::uint32_t part_number,
        std::span<const std::byte> data)
        -> cnetmod::task<std::expected<multipart_part_info, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto complete_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto abort_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>>;

    [[nodiscard]] virtual auto purge_expired_multiparts(std::chrono::seconds max_age)
        -> cnetmod::task<std::expected<std::size_t, cnetboot::framework::error::error_code>>;
};

class local_object_storage final : public object_storage
{
public:
    explicit local_object_storage(std::filesystem::path root_dir, bool persistent = false);
    [[nodiscard]] auto durable() const noexcept -> bool override
    {
        return persistent_;
    }

    [[nodiscard]] auto put(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::span<const std::byte> data,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto put_stream(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        upload_source next,
        std::size_t limit,
        std::string content_type)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto get(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
        -> cnetmod::task<
            std::expected<std::vector<std::byte>, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto remove(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto stat(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto get_range(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::uint64_t offset,
        std::uint64_t length)
        -> cnetmod::task<
            std::expected<std::vector<std::byte>, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto init_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<
            std::expected<multipart_upload_info, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto upload_part(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id,
        std::uint32_t part_number,
        std::span<const std::byte> data)
        -> cnetmod::task<
            std::expected<multipart_part_info, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto complete_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id)
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto abort_multipart(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> override;

    [[nodiscard]] auto purge_expired_multiparts(std::chrono::seconds max_age)
        -> cnetmod::task<std::expected<std::size_t, cnetboot::framework::error::error_code>> override;

private:
    [[nodiscard]] auto resolve_path(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key) const
        -> std::expected<std::filesystem::path, cnetboot::framework::error::error_code>;

    [[nodiscard]] auto resolve_multipart_dir(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view upload_id) const
        -> std::expected<std::filesystem::path, cnetboot::framework::error::error_code>;

    std::filesystem::path root_dir_;
    bool persistent_{};
};

} // namespace cnetboot::framework::storage
