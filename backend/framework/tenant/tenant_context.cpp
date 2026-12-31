module cnetboot.framework.tenant;

import std;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.web.error_response;

namespace cnetboot::framework::tenant {

auto is_valid_tenant_id(std::string_view tenant_id) noexcept -> bool
{
    if (tenant_id.empty() || tenant_id.size() > 64U)
        return false;
    return std::ranges::all_of(tenant_id, [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    });
}

auto validate_tenant_options(const tenant_options& options) -> std::expected<void, std::string>
{
    if (options.header_name.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected{"tenant.header_name must not be empty"};
    if (!is_valid_tenant_id(options.default_tenant))
        return std::unexpected{"tenant.default_tenant must match [a-z0-9_-]{1,64}"};
    return {};
}

auto scoped_cache_key(std::string_view tenant_id, std::string_view key) -> std::string
{
    const auto effective = tenant_id.empty() ? std::string_view{"default"} : tenant_id;
    return std::format("t:{}:{}", effective, key);
}

auto current_tenant(const cnetmod::http::request_context& request) -> std::string_view
{
    if (const auto* ctx = request.scope().find<tenant_context>(); ctx != nullptr)
        return ctx->tenant_id;
    return "default";
}

auto tenant_middleware(tenant_options options) -> cnetmod::http::middleware_fn
{
    return [opts = std::move(options)](
               cnetmod::http::request_context& request,
               cnetmod::http::next_fn next) -> cnetmod::task<void> {
        if (!opts.enabled)
        {
            co_await next();
            co_return;
        }

        const auto header_val = request.get_header(opts.header_name);
        if (header_val.empty())
        {
            if (opts.require_header)
            {
                cnetboot::framework::web::respond_error(
                    request,
                    cnetboot::framework::error::error_code::tenant_invalid,
                    "X-Tenant-ID header is required");
                co_return;
            }
            request.scope().bind(
                std::make_shared<tenant_context>(tenant_context{
                    .tenant_id = opts.default_tenant,
                    .from_header = false,
                }));
            request.resp().set_header(opts.header_name, opts.default_tenant);
            co_await next();
            co_return;
        }

        if (!is_valid_tenant_id(header_val))
        {
            cnetboot::framework::web::respond_error(
                request,
                cnetboot::framework::error::error_code::tenant_invalid);
            co_return;
        }

        request.scope().bind(
            std::make_shared<tenant_context>(tenant_context{
                .tenant_id = std::string{header_val},
                .from_header = true,
            }));
        request.resp().set_header(opts.header_name, header_val);
        co_await next();
    };
}

} // namespace cnetboot::framework::tenant
