module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetboot.framework.web.response;
import cnetboot.framework.web.wire;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware;
import cnetboot.framework.error;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.tenant;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.idempotency;
import cnetboot.framework.web.rate_limit;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.trace_debug;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace tenant_ctx = fw::tenant;
namespace web = fw::web;
} // namespace

namespace {
constexpr std::size_t request_body_limit{1024 * 1024};
}

void platform_module::register_middleware(app::composition_context& context)
{
    auto& di = context.components;

    std::shared_ptr<const web::edge_options> edge;
    std::shared_ptr<const tenant_ctx::tenant_options> tenant;
    if (!kernel_only_)
    {
        edge = di.get<app::options_monitor<web::edge_options>>(web::edge_section_name).current();
        tenant = di.get<app::options_monitor<tenant_ctx::tenant_options>>("tenant").current();
    }
    const auto platform = di.get<app::options_monitor<platform_options>>("platform").current();

    auto rl_store = di.shared<web::distributed_rate_limit_store>();
    auto idem_store = di.shared<web::idempotency_store>();
    auto metrics = di.shared<cnetmod::metrics_collector>();
    auto drain = di.shared<fw::saas::drain_tracker>();
    const auto* trace_debug_env = std::getenv("CNETBOOT_TRACE_DEBUG");
    const bool trace_debug_enabled = platform->trace_debug_log ||
        (trace_debug_env != nullptr && std::string_view{trace_debug_env} == "1");

    // Native cnetmod production edge & observability pipeline (outer -> inner):
    // recover -> request_id -> W3C tracing -> Prometheus metrics -> access_log -> CORS
    if (web::wire::enabled())
        context.middleware.push_back(web::wire::adapt_errors());
    context.middleware.push_back(cnetmod::recover());
    context.middleware.push_back(cnetmod::request_id());
    if (auto trace_mw = cnetmod::http::tracing::tracing_middleware({
            .emit_response_traceparent = true,
            .on_end = [](const cnetmod::http::tracing::completed_span& span) {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(span.elapsed).count();
                logger::debug{
                    "trace_id={} span_id={} {} {} status={} elapsed_us={}",
                    span.context.trace_id,
                    span.context.span_id,
                    span.method,
                    span.path,
                    span.status_code,
                    us
                };
            },
        }))
    {
        context.middleware.push_back(std::move(trace_mw));
    }
    context.middleware.push_back(cnetmod::metrics_middleware(*metrics));
    context.middleware.push_back(
        cnetmod::access_log({
            .lv = logger::level::info,
            .format = trace_debug_enabled ? cnetmod::access_log_format::http
                                          : cnetmod::access_log_format::brief,
            .dump = trace_debug_enabled ? cnetmod::access_log_dump::always
                                        : cnetmod::access_log_dump::error_only,
            .log_request_body = false,
            .log_response_body = false,
            .redact_sensitive_headers = true,
        }));
    context.middleware.push_back(
        cnetmod::cors({
            .allow_origins = cors_allow_origins_,
            .allow_methods = {"GET", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"},
            .allow_headers =
                {"Content-Type",
                    "Authorization",
                    "X-API-Key",
                    "X-Tenant-Id",
                    "Idempotency-Key",
                    "X-Request-ID",
                    "traceparent"},
            .expose_headers = {"X-Request-ID", "traceparent"},
        }));

    // Application SaaS & security pipeline:
    context.middleware.push_back(
        [drain](cnetmod::http::request_context& req, cnetmod::http::next_fn next) -> cnetmod::task<void> {
            auto entered = drain->try_enter();
            if (!entered)
            {
                req.resp()
                    .set_status(cnetmod::http::status::service_unavailable)
                    .set_header("Connection", "close")
                    .set_body(std::string_view{"{\"error\":\"server_draining\"}"});
                co_return;
            }
            co_await next();
        });
    if (!kernel_only_ && tenant)
        context.middleware.push_back(tenant_ctx::tenant_middleware(*tenant));
    context.middleware.push_back(web::trace_debug_middleware(trace_debug_enabled));
    if (!kernel_only_ && edge)
    {
        context.middleware.push_back(web::distributed_rate_limit_middleware(*edge, rl_store));
        context.middleware.push_back(
            web::idempotency_middleware(
                idem_store,
                web::idempotency_options{.trusted_proxies = edge->trusted_proxies}));
    }
    // body() drains queued chunks, so streaming routes must enforce the
    // transport cap without inspecting a prefix that belongs to the decoder.
    context.middleware.push_back(
        [limit = cnetmod::body_limit(request_body_limit)](
            cnetmod::http::request_context& req,
            cnetmod::http::next_fn next) -> cnetmod::task<void> {
            if (auto stream = req.share_body_stream())
            {
                stream->constrain_limit(request_body_limit);
                if (stream->error())
                {
                    req.resp().set_status(413);
                    co_return;
                }
                co_await next();
            }
            else
                co_await limit(req, std::move(next));
        });
}

} // namespace cnetboot::bootstrap
