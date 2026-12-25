
export module cnetboot.framework.storage.object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::framework::storage {


struct stored_object
{
    std::string tenant_id;
    std::string key;
    std::string content_type;
    std::uint64_t size_bytes{};
};


class object_storage
{
public:
    virtual ~object_storage() = default;

    [[nodiscard]] virtual auto put(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key, std::span<const std::byte> data,
        std::string content_type = "application/octet-stream")
        -> cnetmod::task<std::expected<stored_object, cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto get(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<std::vector<std::byte>,
            cnetboot::framework::error::error_code>> = 0;

    [[nodiscard]] virtual auto remove(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key)
        -> cnetmod::task<std::expected<void, cnetboot::framework::error::error_code>> = 0;
};


class local_object_storage final : public object_storage
{
public:
    explicit local_object_storage(std::filesystem::path root_dir);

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
    [[nodiscard]] auto resolve_path(const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view key) const
        -> std::expected<std::filesystem::path, cnetboot::framework::error::error_code>;

    std::filesystem::path root_dir_;
};

} // namespace cnetboot::framework::storage
