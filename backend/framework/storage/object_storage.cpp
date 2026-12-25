
module cnetboot.framework.storage.object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.path_guard;

namespace cnetboot::framework::storage {
namespace {

using error_code = cnetboot::framework::error::error_code;

} // namespace

local_object_storage::local_object_storage(std::filesystem::path root_dir)
    : root_dir_{std::move(root_dir)}
{
}

auto local_object_storage::resolve_path(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) const -> std::expected<std::filesystem::path, error_code>
{
    return resolve_confined_path(root_dir_, scope.tenant_id(), key);
}

auto local_object_storage::put(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key, std::span<const std::byte> data, std::string content_type)
    -> cnetmod::task<std::expected<stored_object, error_code>>
{
    const auto path = resolve_path(scope, key);
    if (!path)
        co_return std::unexpected{path.error()};

    std::error_code ec;
    std::filesystem::create_directories(path->parent_path(), ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};

    auto temp = *path;
    temp += ".tmp";
    {
        std::ofstream out{temp, std::ios::binary | std::ios::trunc};
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
        if (!data.empty())
            out.write(reinterpret_cast<const char*>(data.data()),
                static_cast<std::streamsize>(data.size()));
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
    }

    std::filesystem::rename(temp, *path, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        co_return std::unexpected{error_code::system_internal_error};
    }

    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = std::move(content_type),
        .size_bytes = data.size(),
    };
}

auto local_object_storage::get(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>>
{
    const auto path = resolve_path(scope, key);
    if (!path)
        co_return std::unexpected{path.error()};

    std::error_code ec;
    const auto st = std::filesystem::symlink_status(*path, ec);
    if (ec || st.type() == std::filesystem::file_type::not_found)
        co_return std::unexpected{error_code::request_not_found};
    if (st.type() == std::filesystem::file_type::symlink)
        co_return std::unexpected{error_code::auth_forbidden};
    if (st.type() != std::filesystem::file_type::regular)
        co_return std::unexpected{error_code::request_invalid_argument};

    std::ifstream in{*path, std::ios::binary | std::ios::ate};
    if (!in)
        co_return std::unexpected{error_code::system_internal_error};
    const auto size = in.tellg();
    if (size < 0)
        co_return std::unexpected{error_code::system_internal_error};
    in.seekg(0, std::ios::beg);

    std::vector<std::byte> buffer(static_cast<std::size_t>(size));
    if (!buffer.empty() && !in.read(reinterpret_cast<char*>(buffer.data()), size))
        co_return std::unexpected{error_code::system_internal_error};
    co_return buffer;
}

auto local_object_storage::remove(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) -> cnetmod::task<std::expected<void, error_code>>
{
    const auto path = resolve_path(scope, key);
    if (!path)
        co_return std::unexpected{path.error()};
    std::error_code ec;
    std::filesystem::remove(*path, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};
    co_return {};
}

} // namespace cnetboot::framework::storage
