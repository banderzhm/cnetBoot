export module cnetboot.tenant.service.file_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.dto.file_dto;

export namespace cnetboot::tenant {

class file_service
{
    using scope_type = framework::saas::tenant_scope;
    template <class T>
    using result = cnetmod::task<std::expected<T, framework::error::error_code>>;
    std::shared_ptr<framework::storage::object_storage> store_;

public:
    static constexpr std::size_t max_upload_bytes = 10U * 1024U * 1024U;
    explicit file_service(std::shared_ptr<framework::storage::object_storage> store);
    auto size(const scope_type& scope, std::string_view key) const -> result<std::uint64_t>;
    auto read_chunk(
        const scope_type& scope,
        std::string_view key,
        std::uint64_t offset,
        std::uint64_t remaining) const -> result<std::vector<std::byte>>;
    auto upload(
        const scope_type& scope,
        std::string_view key,
        std::span<const std::byte> bytes,
        std::string content_type) const -> result<dto::file_upload_response>;
    auto upload_stream(
        const scope_type& scope,
        std::string_view key,
        framework::storage::upload_source next,
        std::string content_type) const -> result<dto::file_upload_response>;
    auto remove(const scope_type& scope, std::string_view key) const -> result<dto::file_delete_response>;
    auto begin(const scope_type& scope, const dto::multipart_init_request& request) const
        -> result<dto::multipart_init_response>;
    auto write_part(
        const scope_type& scope,
        std::string_view id,
        std::uint32_t number,
        std::span<const std::byte> bytes) const -> result<dto::multipart_part_response>;
    auto complete(const scope_type& scope, std::string_view id) const -> result<dto::file_upload_response>;
    auto abort(const scope_type& scope, std::string_view id) const -> result<dto::multipart_abort_response>;
};

} // namespace cnetboot::tenant
