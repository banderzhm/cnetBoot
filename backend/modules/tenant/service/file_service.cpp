module cnetboot.tenant.service.file_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.storage.object_storage;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.tenant.dto.file_dto;

namespace cnetboot::tenant {

using error_code = framework::error::error_code;

namespace {

// Single PUT and multipart completion publish the same stored file.
// Individual parts never enter this path.
auto finish_upload(std::expected<framework::storage::stored_object, error_code> row)
    -> std::expected<dto::file_upload_response, error_code>
{
    if (!row)
        return std::unexpected{row.error()};
    return dto::file_upload_response{
        std::move(row->tenant_id),
        std::move(row->key),
        std::move(row->content_type),
        row->size_bytes
    };
}

} // namespace

file_service::file_service(std::shared_ptr<framework::storage::object_storage> store)
    : store_{std::move(store)}
{
    if (!store_)
        throw std::invalid_argument{"file service requires storage"};
}

auto file_service::size(const scope_type& scope, std::string_view key) const -> result<std::uint64_t>
{
    if (key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};
    const auto info = co_await store_->stat(scope, key);
    if (!info)
        co_return std::unexpected{info.error()};
    co_return info->size_bytes;
}

auto file_service::read_chunk(
    const scope_type& scope,
    std::string_view key,
    std::uint64_t offset,
    std::uint64_t remaining) const -> result<std::vector<std::byte>>
{
    const auto want = std::min<std::uint64_t>(remaining, 64U * 1024U);
    if (!want)
        co_return std::vector<std::byte>{};
    auto chunk = co_await store_->get_range(scope, key, offset, want);
    if (!chunk)
        co_return std::unexpected{chunk.error()};
    if (chunk->empty() || chunk->size() > want)
        co_return std::unexpected{error_code::upstream_unavailable};
    co_return std::move(*chunk);
}

auto file_service::upload(
    const scope_type& scope,
    std::string_view key,
    std::span<const std::byte> bytes,
    std::string content_type) const -> result<dto::file_upload_response>
{
    if (key.empty() || bytes.size() > max_upload_bytes)
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->put(scope, key, bytes, std::move(content_type));
    co_return finish_upload(std::move(row));
}

auto file_service::upload_stream(
    const scope_type& scope,
    std::string_view key,
    framework::storage::upload_source next,
    std::string content_type) const -> result<dto::file_upload_response>
{
    if (key.empty() || !next)
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row =
        co_await store_->put_stream(scope, key, std::move(next), max_upload_bytes, std::move(content_type));
    co_return finish_upload(std::move(row));
}

auto file_service::remove(const scope_type& scope, std::string_view key) const
    -> result<dto::file_delete_response>
{
    if (key.empty())
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->remove(scope, key);
    if (!row)
        co_return std::unexpected{row.error()};
    co_return dto::file_delete_response{std::string{key}, true};
}

auto file_service::begin(const scope_type& scope, const dto::multipart_init_request& request) const
    -> result<dto::multipart_init_response>
{
    if (!request.key || request.key->empty())
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->init_multipart(
        scope,
        *request.key,
        request.contentType.value_or("application/octet-stream"));
    if (!row)
        co_return std::unexpected{row.error()};
    co_return dto::multipart_init_response{row->upload_id, row->tenant_id, row->key, row->content_type};
}

auto file_service::write_part(
    const scope_type& scope,
    std::string_view id,
    std::uint32_t number,
    std::span<const std::byte> bytes) const -> result<dto::multipart_part_response>
{
    if (id.empty() || !number || bytes.size() > max_upload_bytes)
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->upload_part(scope, id, number, bytes);
    if (!row)
        co_return std::unexpected{row.error()};
    co_return dto::multipart_part_response{std::string{id}, row->part_number, row->size_bytes, row->etag};
}

auto file_service::complete(const scope_type& scope, std::string_view id) const
    -> result<dto::file_upload_response>
{
    if (id.empty())
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->complete_multipart(scope, id);
    co_return finish_upload(std::move(row));
}

auto file_service::abort(const scope_type& scope, std::string_view id) const
    -> result<dto::multipart_abort_response>
{
    if (id.empty())
        co_return std::unexpected{error_code::request_invalid_argument};
    auto row = co_await store_->abort_multipart(scope, id);
    if (!row)
        co_return std::unexpected{row.error()};
    co_return dto::multipart_abort_response{std::string{id}, true};
}

} // namespace cnetboot::tenant
