module cnetboot.framework.web.file_transfer;

import std;
import cnetmod.core.buffer;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.semantics;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.query;

namespace cnetboot::framework::web {
auto detail::limit_upload(cnetmod::http::request_context& req, std::size_t limit) -> bool
{
    if (auto stream = req.share_body_stream())
        stream->constrain_limit(limit);
    const auto length = req.get_header("Content-Length");
    if (!length.empty())
    {
        std::size_t size{};
        const auto [end, ec] = std::from_chars(length.data(), length.data() + length.size(), size);
        if (ec != std::errc{} || end != length.data() + length.size() || size > limit)
            return false;
    }
    return !req.body_stream_error() && req.received_body_bytes() <= limit;
}

auto detail::upload_reader::next()
    -> cnetmod::task<std::expected<std::span<const std::byte>, error::error_code>>
{
    if (!prefix_.empty())
    {
        const auto prefix = std::exchange(prefix_, std::string_view{});
        co_return std::as_bytes(std::span{prefix.data(), prefix.size()});
    }
    for (;;)
    {
        chunk_ = co_await req_.receive_body_chunk();
        if (req_.body_stream_error()) co_return std::unexpected{error::error_code::request_invalid_argument};
        if (!chunk_) co_return std::span<const std::byte>{};
        if (!chunk_->empty()) co_return std::as_bytes(std::span{chunk_->data(), chunk_->size()});
    }
}

namespace {

struct byte_range
{
    std::uint64_t start{0};
    std::uint64_t end{0};
};

/// Parses a single RFC 9110 byte range ("bytes=start-end", "bytes=start-", "bytes=-suffix").
[[nodiscard]] auto parse_single_byte_range(std::string_view header, std::uint64_t total)
    -> std::optional<byte_range>
{
    if (total == 0U || !header.starts_with("bytes="))
        return std::nullopt;
    const auto spec = header.substr(6);
    if (spec.empty() || spec.contains(','))
        return std::nullopt;
    const auto dash = spec.find('-');
    if (dash == std::string_view::npos)
        return std::nullopt;

    const auto left = spec.substr(0, dash);
    const auto right = spec.substr(dash + 1);
    if (left.empty() && right.empty())
        return std::nullopt;

    if (left.empty())
    {
        std::uint64_t suffix = 0;
        const auto [p, ec] = std::from_chars(right.data(), right.data() + right.size(), suffix);
        if (ec != std::errc{} || p != right.data() + right.size() || suffix == 0U)
            return std::nullopt;
        const auto len = std::min(suffix, total);
        return byte_range{.start = total - len, .end = total - 1U};
    }

    std::uint64_t start = 0;
    {
        const auto [p, ec] = std::from_chars(left.data(), left.data() + left.size(), start);
        if (ec != std::errc{} || p != left.data() + left.size() || start >= total)
            return std::nullopt;
    }

    if (right.empty())
        return byte_range{.start = start, .end = total - 1U};

    std::uint64_t end = 0;
    {
        const auto [p, ec] = std::from_chars(right.data(), right.data() + right.size(), end);
        if (ec != std::errc{} || p != right.data() + right.size() || end < start)
            return std::nullopt;
    }
    return byte_range{.start = start, .end = std::min(end, total - 1U)};
}

[[nodiscard]] auto sanitize_download_filename(std::string_view key) -> std::string
{
    const auto slash = key.find_last_of("/\\");
    const std::string_view base =
        slash == std::string_view::npos ? key : key.substr(slash + 1);
    std::string out;
    out.reserve(base.size());
    for (const char ch : base)
    {
        const unsigned char u = static_cast<unsigned char>(ch);
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
            (u >= '0' && u <= '9') || ch == '.' || ch == '_' || ch == '-')
        {
            out.push_back(ch);
        }
    }
    if (out.empty() || out == "." || out == "..")
        return "download.bin";
    return out;
}

} // namespace

[[nodiscard]] auto parse_part_number_param(std::string_view raw)
    -> std::optional<std::uint32_t>
{
    if (raw.empty())
        return std::nullopt;
    std::uint32_t value = 0;
    const auto [p, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (ec != std::errc{} || p != raw.data() + raw.size() || value == 0U)
        return std::nullopt;
    return value;
}

void send_attachment(cnetmod::http::request_context& req, std::string_view key,
    std::uint64_t total, chunk_reader read, bool head)
{

    const auto range_hdr = req.get_header("Range");
    std::uint64_t start = 0U;
    std::uint64_t end = total == 0U ? 0U : total - 1U;
    bool partial = false;
    if (!head && !range_hdr.empty())
    {
        const auto parsed = parse_single_byte_range(range_hdr, total);
        if (!parsed)
        {
            req.resp()
                .set_status(cnetmod::http::status::range_not_satisfiable)
                .set_header("Accept-Ranges", "bytes")
                .set_header("Content-Range", std::format("bytes */{}", total));
            return;
        }
        start = parsed->start;
        end = parsed->end;
        partial = true;
    }

    const std::uint64_t content_length =
        total == 0U ? 0U : (end - start + 1U);
    const auto filename = sanitize_download_filename(key);
    auto& resp = req.resp();
    resp.set_status(partial
            ? cnetmod::http::status::partial_content
            : cnetmod::http::status::ok)
        .set_header("Content-Type", "application/octet-stream")
        .set_header("Accept-Ranges", "bytes")
        .set_header("Content-Length", std::to_string(content_length))
        .set_header("X-Content-Type-Options", "nosniff")
        .set_header("Content-Disposition",
            std::format("attachment; filename=\"{}\"", filename));
    if (partial)
    {
        resp.set_header("Content-Range",
            std::format("bytes {}-{}/{}", start, end, total));
    }
    if (head || content_length == 0U)
        return;

    struct stream_cursor
    {
        chunk_reader read;
        std::uint64_t offset{0};
        std::uint64_t remaining{0};
    };
    auto cursor = std::make_shared<stream_cursor>(stream_cursor{
        .read = std::move(read),
        .offset = start,
        .remaining = content_length,
    });
    auto body_source = std::make_shared<cnetmod::http::response_body_source>(
        [cursor](cnetmod::cancel_token& token)
            -> cnetmod::task<std::optional<cnetmod::http::request_body_chunk>>
        {
            if (token.is_cancelled() || cursor->remaining == 0U)
                co_return std::nullopt;
            const auto chunk = co_await cursor->read(cursor->offset, cursor->remaining);
            if (!chunk || chunk->empty() || chunk->size() > cursor->remaining)
            {
                // Headers already advertise a fixed length. A short read is not EOF.
                token.cancel();
                cursor->remaining = 0U;
                co_return std::nullopt;
            }
            cursor->offset += chunk->size();
            cursor->remaining -= chunk->size();
            cnetmod::http::request_body_chunk out(chunk->size());
            std::memcpy(out.data(), chunk->data(), chunk->size());
            co_return out;
        },
        content_length);
    resp.set_body_source(std::move(body_source));
}

} // namespace cnetboot::framework::web
