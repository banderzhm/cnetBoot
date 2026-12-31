export module cnetboot.framework.web.file_transfer;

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

export namespace cnetboot::framework::web {

using chunk_reader = std::function<cnetmod::task<std::expected<std::vector<std::byte>, error::error_code>>(
    std::uint64_t offset,
    std::uint64_t remaining)>;

void send_attachment(
    cnetmod::http::request_context& req,
    std::string_view key,
    std::uint64_t total,
    chunk_reader read,
    bool head = false);

[[nodiscard]] auto parse_part_number_param(std::string_view raw) -> std::optional<std::uint32_t>;

namespace detail {

[[nodiscard]] auto limit_upload(cnetmod::http::request_context& req, std::size_t limit) -> bool;

class upload_reader
{
    cnetmod::http::request_context& req_;
    std::string_view prefix_;
    std::optional<cnetmod::http::request_body_chunk> chunk_;

public:
    explicit upload_reader(cnetmod::http::request_context& req)
        : req_{req},
          prefix_{req.body()}
    {}
    auto next() -> cnetmod::task<std::expected<std::span<const std::byte>, error::error_code>>;
};

} // namespace detail

// The service owns file policy and persistence. The adapter only handles HTTP.
template <class Files>
class file_transfer
{
    std::shared_ptr<Files> files_;
    std::shared_ptr<saas::tenant_capsule_store> capsules_;

public:
    file_transfer(std::shared_ptr<Files> files, std::shared_ptr<saas::tenant_capsule_store> capsules)
        : files_{std::move(files)},
          capsules_{std::move(capsules)}
    {}

    template <class Response>
    auto upload() const
    {
        return [files = files_, capsules = capsules_](
                   cnetmod::http::request_context& req) -> cnetmod::task<void> {
            const auto scope = api_router::extract_scope(req, capsules.get());
            if (!scope)
            {
                respond_error(req, scope.error());
                co_return;
            }
            const auto key = query::value(route_query(req), "key");
            if (!key || key->empty())
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            if (!detail::limit_upload(req, Files::max_upload_bytes))
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            const auto raw_ct = req.get_header("Content-Type");
            std::string content_type = raw_ct.empty() ? std::string{"application/octet-stream"}
                                                      : std::string{raw_ct};
            const bool form_data = cnetmod::http::parse_content_type(content_type).mime ==
                "multipart/form-data";
            if (!form_data && req.has_body_stream())
            {
                detail::upload_reader source{req};
                auto response = co_await files->upload_stream(
                    *scope,
                    *key,
                    [&source] { return source.next(); },
                    std::move(content_type));
                api_router::respond_expected<Response>(
                    req,
                    std::move(response),
                    cnetmod::http::status::created);
                co_return;
            }
            const auto payload = co_await req.read_full_body();
            if (req.body_stream_error() || payload.size() > Files::max_upload_bytes)
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            std::span<const std::byte> bytes{};
            if (form_data)
            {
                const auto form = req.parse_form();
                if (!form || (*form)->file_count() == 0U)
                {
                    respond_error(req, error::error_code::request_invalid_argument);
                    co_return;
                }
                const auto& uploaded_file = (*form)->all_files().front();
                if (uploaded_file.size() > Files::max_upload_bytes)
                {
                    respond_error(req, error::error_code::request_invalid_argument);
                    co_return;
                }
                if (!uploaded_file.content_type.empty())
                    content_type = uploaded_file.content_type;
                bytes = std::span<const std::byte>{uploaded_file.data};
            }
            else
            {
                bytes = std::span<const std::byte>{
                    reinterpret_cast<const std::byte*>(payload.data()),
                    payload.size(),
                };
            }
            auto response = co_await files->upload(*scope, *key, bytes, std::move(content_type));
            api_router::respond_expected<Response>(
                req,
                std::move(response),
                cnetmod::http::status::created);
        };
    }

    auto download(bool head = false) const
    {
        return [files = files_, capsules = capsules_, head](
                   cnetmod::http::request_context& req) -> cnetmod::task<void> {
            const auto scope = api_router::extract_scope(req, capsules.get());
            if (!scope)
            {
                respond_error(req, scope.error());
                co_return;
            }
            const auto key = query::value(route_query(req), "key");
            if (!key || key->empty())
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            const auto info = co_await files->size(*scope, *key);
            if (!info)
            {
                respond_error(req, info.error());
                co_return;
            }

            send_attachment(
                req,
                *key,
                *info,
                [files, scope = *scope, key = *key](std::uint64_t offset, std::uint64_t remaining) {
                    return files->read_chunk(scope, key, offset, remaining);
                },
                head);
        };
    }

    template <class Response>
    auto part() const
    {
        return [files = files_, capsules = capsules_](
                   cnetmod::http::request_context& req) -> cnetmod::task<void> {
            const auto scope = api_router::extract_scope(req, capsules.get());
            if (!scope)
            {
                respond_error(req, scope.error());
                co_return;
            }
            const auto upload_id = route_parameter(req, "uploadId");
            const auto part_num = parse_part_number_param(route_parameter(req, "partNumber"));
            if (upload_id.empty() || !part_num || !detail::limit_upload(req, Files::max_upload_bytes))
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            const auto payload = co_await req.read_full_body();
            if (req.body_stream_error() || payload.size() > Files::max_upload_bytes)
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            const auto bytes = std::span<const std::byte>{
                reinterpret_cast<const std::byte*>(payload.data()),
                payload.size(),
            };
            auto response = co_await files->write_part(*scope, upload_id, *part_num, bytes);
            api_router::respond_expected<Response>(req, std::move(response), cnetmod::http::status::ok);
        };
    }

    template <class Response>
    auto complete() const
    {
        return [files = files_, capsules = capsules_](
                   cnetmod::http::request_context& req) -> cnetmod::task<void> {
            const auto scope = api_router::extract_scope(req, capsules.get());
            if (!scope)
            {
                respond_error(req, scope.error());
                co_return;
            }
            const auto upload_id = route_parameter(req, "uploadId");
            if (upload_id.empty())
            {
                respond_error(req, error::error_code::request_invalid_argument);
                co_return;
            }
            auto response = co_await files->complete(*scope, upload_id);
            api_router::respond_expected<Response>(
                req,
                std::move(response),
                cnetmod::http::status::created);
        };
    }
};

} // namespace cnetboot::framework::web
