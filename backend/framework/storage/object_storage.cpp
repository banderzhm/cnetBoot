module cnetboot.framework.storage.object_storage;

import std;
import cnetmod.coro.task;
import cnetboot.framework.crypto;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.storage.path_guard;

namespace cnetboot::framework::storage {
namespace {

using error_code = cnetboot::framework::error::error_code;

constexpr std::uint32_t max_multipart_parts{10000U};
constexpr std::size_t stream_merge_buffer_bytes{64U * 1024U};

[[nodiscard]] auto is_valid_upload_id(std::string_view id) noexcept -> bool
{
    if (id.size() < 16U || id.size() > 64U)
        return false;
    for (const char ch : id)
    {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    }
    return true;
}

[[nodiscard]] auto generate_upload_id() -> std::string
{
    std::random_device rd;
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i)
    {
        const auto byte = static_cast<unsigned int>(rd() & 0xFFU);
        out.push_back(hex[(byte >> 4U) & 0xFU]);
        out.push_back(hex[byte & 0xFU]);
    }
    return out;
}

[[nodiscard]] auto parse_part_filename(std::string_view filename) -> std::optional<std::uint32_t>
{
    if (!filename.starts_with("part-") || !filename.ends_with(".bin"))
        return std::nullopt;
    const auto digits = filename.substr(5, filename.size() - 9);
    if (digits.empty())
        return std::nullopt;
    std::uint32_t num = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), num);
    if (ec != std::errc{} || ptr != digits.data() + digits.size() || num == 0)
        return std::nullopt;
    return num;
}

} // namespace

auto object_storage::stat(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
    -> cnetmod::task<std::expected<stored_object, error_code>>
{
    const auto data = co_await get(scope, key);
    if (!data)
        co_return std::unexpected{data.error()};
    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = "application/octet-stream",
        .size_bytes = data->size(),
    };
}

auto object_storage::get_range(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    std::uint64_t offset,
    std::uint64_t length) -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>>
{
    const auto data = co_await get(scope, key);
    if (!data)
        co_return std::unexpected{data.error()};
    if (offset > data->size())
        co_return std::unexpected{error_code::request_invalid_argument};
    const auto available = static_cast<std::uint64_t>(data->size()) - offset;
    const auto take = static_cast<std::size_t>(std::min(available, length));
    co_return std::vector<std::byte>{
        data->begin() + static_cast<std::ptrdiff_t>(offset),
        data->begin() + static_cast<std::ptrdiff_t>(offset + take),
    };
}

auto object_storage::put_stream(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    upload_source next,
    std::size_t limit,
    std::string content_type) -> cnetmod::task<std::expected<stored_object, error_code>>
{
    // Backends requiring a complete payload (e.g. signed PUT) buffer at most limit bytes.
    std::vector<std::byte> payload;
    for (;;)
    {
        auto chunk = co_await next();
        if (!chunk)
            co_return std::unexpected{chunk.error()};
        if (chunk->empty())
            break;
        if (chunk->size() > limit - payload.size())
            co_return std::unexpected{error_code::request_invalid_argument};
        payload.insert(payload.end(), chunk->begin(), chunk->end());
    }
    co_return co_await put(scope, key, payload, std::move(content_type));
}

auto object_storage::init_multipart(
    const cnetboot::framework::saas::tenant_scope&,
    std::string_view,
    std::string) -> cnetmod::task<std::expected<multipart_upload_info, error_code>>
{
    co_return std::unexpected{error_code::request_method_not_allowed};
}

auto object_storage::upload_part(
    const cnetboot::framework::saas::tenant_scope&,
    std::string_view,
    std::uint32_t,
    std::span<const std::byte>) -> cnetmod::task<std::expected<multipart_part_info, error_code>>
{
    co_return std::unexpected{error_code::request_method_not_allowed};
}

auto object_storage::complete_multipart(const cnetboot::framework::saas::tenant_scope&, std::string_view)
    -> cnetmod::task<std::expected<stored_object, error_code>>
{
    co_return std::unexpected{error_code::request_method_not_allowed};
}

auto object_storage::abort_multipart(const cnetboot::framework::saas::tenant_scope&, std::string_view)
    -> cnetmod::task<std::expected<void, error_code>>
{
    co_return std::unexpected{error_code::request_method_not_allowed};
}

auto object_storage::purge_expired_multiparts(std::chrono::seconds)
    -> cnetmod::task<std::expected<std::size_t, error_code>>
{
    co_return std::size_t{0};
}

local_object_storage::local_object_storage(std::filesystem::path root_dir, bool persistent)
    : root_dir_{std::move(root_dir)},
      persistent_{persistent}
{}

auto local_object_storage::resolve_path(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key) const -> std::expected<std::filesystem::path, error_code>
{
    return resolve_confined_path(root_dir_, scope.tenant_id(), key);
}

auto local_object_storage::put(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    std::span<const std::byte> data,
    std::string content_type) -> cnetmod::task<std::expected<stored_object, error_code>>
{
    auto once = [data]() mutable -> cnetmod::task<std::expected<std::span<const std::byte>, error_code>> {
        co_return std::exchange(data, std::span<const std::byte>{});
    };
    co_return co_await put_stream(scope, key, std::move(once), data.size(), std::move(content_type));
}

auto local_object_storage::put_stream(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    upload_source next,
    std::size_t limit,
    std::string content_type) -> cnetmod::task<std::expected<stored_object, error_code>>
{
    const auto path = resolve_path(scope, key);
    if (!path)
        co_return std::unexpected{path.error()};
    std::error_code ec;
    std::filesystem::create_directories(path->parent_path(), ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};

    struct staging_file
    {
        std::filesystem::path path;
        ~staging_file()
        {
            std::error_code ignored;
            if (!path.empty())
                std::filesystem::remove(path, ignored);
        }
    };
    staging_file temp{*path};
    temp.path += "." + generate_upload_id() + ".tmp";
    std::ofstream out{temp.path, std::ios::binary | std::ios::trunc};
    if (!out)
        co_return std::unexpected{error_code::system_internal_error};
    std::size_t size = 0;
    for (;;)
    {
        auto chunk = co_await next();
        if (!chunk)
            co_return std::unexpected{chunk.error()};
        if (chunk->empty())
            break;
        if (chunk->size() > limit - size)
            co_return std::unexpected{error_code::request_invalid_argument};
        out.write(
            reinterpret_cast<const char*>(chunk->data()),
            static_cast<std::streamsize>(chunk->size()));
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
        size += chunk->size();
    }
    out.close();
    if (!out)
        co_return std::unexpected{error_code::system_internal_error};
    std::filesystem::rename(temp.path, *path, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};
    temp.path.clear();
    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = std::move(content_type),
        .size_bytes = size,
    };
}

auto local_object_storage::get(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
    -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>>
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

auto local_object_storage::remove(
    const cnetboot::framework::saas::tenant_scope& scope,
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

auto local_object_storage::resolve_multipart_dir(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view upload_id) const -> std::expected<std::filesystem::path, error_code>
{
    if (!is_valid_upload_id(upload_id))
        return std::unexpected{error_code::request_invalid_argument};
    return resolve_confined_path(root_dir_, scope.tenant_id(), std::format(".multipart/{}", upload_id));
}

auto local_object_storage::stat(const cnetboot::framework::saas::tenant_scope& scope, std::string_view key)
    -> cnetmod::task<std::expected<stored_object, error_code>>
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

    const auto size = std::filesystem::file_size(*path, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};

    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = "application/octet-stream",
        .size_bytes = size,
    };
}

auto local_object_storage::get_range(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    std::uint64_t offset,
    std::uint64_t length) -> cnetmod::task<std::expected<std::vector<std::byte>, error_code>>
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

    const auto total = std::filesystem::file_size(*path, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};
    if (offset > total)
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto to_read = static_cast<std::size_t>(std::min(total - offset, length));
    std::vector<std::byte> buffer(to_read);
    if (to_read == 0U)
        co_return buffer;

    std::ifstream in{*path, std::ios::binary};
    if (!in)
        co_return std::unexpected{error_code::system_internal_error};
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(to_read)))
        co_return std::unexpected{error_code::system_internal_error};
    co_return buffer;
}

auto local_object_storage::init_multipart(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view key,
    std::string content_type) -> cnetmod::task<std::expected<multipart_upload_info, error_code>>
{
    if (const auto target = resolve_path(scope, key); !target)
        co_return std::unexpected{target.error()};

    const auto upload_id = generate_upload_id();
    const auto dir = resolve_multipart_dir(scope, upload_id);
    if (!dir)
        co_return std::unexpected{dir.error()};

    std::error_code ec;
    std::filesystem::create_directories(*dir, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};

    const auto meta_path = *dir / "meta.txt";
    std::ofstream meta{meta_path, std::ios::binary | std::ios::trunc};
    if (!meta)
        co_return std::unexpected{error_code::system_internal_error};
    meta << key << '\n' << content_type << '\n';
    if (!meta)
        co_return std::unexpected{error_code::system_internal_error};

    co_return multipart_upload_info{
        .upload_id = upload_id,
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::string{key},
        .content_type = std::move(content_type),
    };
}

auto local_object_storage::upload_part(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view upload_id,
    std::uint32_t part_number,
    std::span<const std::byte> data) -> cnetmod::task<std::expected<multipart_part_info, error_code>>
{
    if (part_number == 0U || part_number > max_multipart_parts)
        co_return std::unexpected{error_code::request_invalid_argument};

    const auto dir = resolve_multipart_dir(scope, upload_id);
    if (!dir)
        co_return std::unexpected{dir.error()};

    std::error_code ec;
    if (!std::filesystem::is_regular_file(*dir / "meta.txt", ec))
        co_return std::unexpected{error_code::request_not_found};

    const auto part_path = *dir / std::format("part-{:06}.bin", part_number);
    auto temp = part_path;
    temp += ".tmp";
    {
        std::ofstream out{temp, std::ios::binary | std::ios::trunc};
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
        if (!data.empty())
            out.write(
                reinterpret_cast<const char*>(data.data()),
                static_cast<std::streamsize>(data.size()));
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
    }

    std::filesystem::rename(temp, part_path, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        co_return std::unexpected{error_code::system_internal_error};
    }

    co_return multipart_part_info{
        .part_number = part_number,
        .size_bytes = data.size(),
        .etag = cnetboot::framework::crypto::sha256_hex(data),
    };
}

auto local_object_storage::complete_multipart(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view upload_id) -> cnetmod::task<std::expected<stored_object, error_code>>
{
    const auto dir = resolve_multipart_dir(scope, upload_id);
    if (!dir)
        co_return std::unexpected{dir.error()};

    std::string key;
    std::string content_type;
    {
        std::ifstream meta{*dir / "meta.txt", std::ios::binary};
        if (!meta)
            co_return std::unexpected{error_code::request_not_found};
        std::getline(meta, key);
        std::getline(meta, content_type);
    }
    if (key.empty())
        co_return std::unexpected{error_code::system_internal_error};
    if (content_type.empty())
        content_type = "application/octet-stream";

    const auto target = resolve_path(scope, key);
    if (!target)
        co_return std::unexpected{target.error()};

    std::error_code ec;
    std::vector<std::pair<std::uint32_t, std::filesystem::path>> parts;
    for (const auto& entry : std::filesystem::directory_iterator(*dir, ec))
    {
        if (!entry.is_regular_file())
            continue;
        if (const auto num = parse_part_filename(entry.path().filename().string()))
            parts.emplace_back(*num, entry.path());
    }
    if (ec || parts.empty())
        co_return std::unexpected{error_code::request_invalid_argument};

    std::ranges::sort(parts, {}, &std::pair<std::uint32_t, std::filesystem::path>::first);

    std::filesystem::create_directories(target->parent_path(), ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};

    auto temp = *target;
    temp += ".tmp";
    std::uint64_t total_bytes = 0;
    {
        std::ofstream out{temp, std::ios::binary | std::ios::trunc};
        if (!out)
            co_return std::unexpected{error_code::system_internal_error};
        std::vector<char> chunk(stream_merge_buffer_bytes);
        for (const auto& [num, part_path] : parts)
        {
            (void)num;
            std::ifstream in{part_path, std::ios::binary};
            if (!in)
                co_return std::unexpected{error_code::system_internal_error};
            while (in)
            {
                in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                const auto got = in.gcount();
                if (got > 0)
                {
                    out.write(chunk.data(), got);
                    if (!out)
                        co_return std::unexpected{error_code::system_internal_error};
                    total_bytes += static_cast<std::uint64_t>(got);
                }
            }
        }
    }

    std::filesystem::rename(temp, *target, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        co_return std::unexpected{error_code::system_internal_error};
    }

    std::filesystem::remove_all(*dir, ec);
    co_return stored_object{
        .tenant_id = std::string{scope.tenant_id()},
        .key = std::move(key),
        .content_type = std::move(content_type),
        .size_bytes = total_bytes,
    };
}

auto local_object_storage::abort_multipart(
    const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view upload_id) -> cnetmod::task<std::expected<void, error_code>>
{
    const auto dir = resolve_multipart_dir(scope, upload_id);
    if (!dir)
        co_return std::unexpected{dir.error()};
    std::error_code ec;
    std::filesystem::remove_all(*dir, ec);
    if (ec)
        co_return std::unexpected{error_code::system_internal_error};
    co_return {};
}

auto local_object_storage::purge_expired_multiparts(std::chrono::seconds max_age)
    -> cnetmod::task<std::expected<std::size_t, error_code>>
{
    std::error_code ec;
    if (!std::filesystem::is_directory(root_dir_, ec))
        co_return std::size_t{0};

    const auto now = std::filesystem::file_time_type::clock::now();
    std::vector<std::filesystem::path> expired_dirs;

    for (const auto& tenant_entry : std::filesystem::directory_iterator(root_dir_, ec))
    {
        if (!tenant_entry.is_directory())
            continue;
        const auto mp_root = tenant_entry.path() / ".multipart";
        std::error_code mp_ec;
        if (!std::filesystem::is_directory(mp_root, mp_ec))
            continue;

        for (const auto& upload_entry : std::filesystem::directory_iterator(mp_root, mp_ec))
        {
            if (!upload_entry.is_directory())
                continue;
            const auto name = upload_entry.path().filename().string();
            if (!is_valid_upload_id(name))
                continue;

            std::error_code ts_ec;
            const auto meta = upload_entry.path() / "meta.txt";
            const auto mtime = std::filesystem::is_regular_file(meta, ts_ec)
                ? std::filesystem::last_write_time(meta, ts_ec)
                : std::filesystem::last_write_time(upload_entry.path(), ts_ec);
            if (ts_ec)
                continue;

            const auto age = std::chrono::duration_cast<std::chrono::seconds>(now - mtime);
            if (max_age <= std::chrono::seconds{0} || age >= max_age)
                expired_dirs.push_back(upload_entry.path());
        }
    }

    std::size_t purged = 0;
    for (const auto& expired : expired_dirs)
    {
        std::error_code rm_ec;
        std::filesystem::remove_all(expired, rm_ec);
        if (!rm_ec)
            ++purged;
    }
    co_return purged;
}

} // namespace cnetboot::framework::storage
