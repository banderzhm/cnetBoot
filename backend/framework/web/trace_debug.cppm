/**
 * @brief Request-scoped trace debug logger correlating W3C traceparent,
 *        X-Request-ID, tenant_id, user_id, HTTP status, and elapsed duration.
 */
export module cnetboot.framework.web.trace_debug;

import std;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware.tracing;
import cnetboot.framework.security.current_user;
import cnetboot.framework.tenant;

export namespace cnetboot::framework::web {

struct trace_snapshot
{
    std::string trace_id;
    std::string span_id;
    std::string request_id;
    std::string tenant_id;
    std::int64_t user_id{};
    std::string method;
    std::string path;
};

/// Extracts all active correlation fields from a live request_context.
[[nodiscard]] inline auto extract_trace_snapshot(
    cnetmod::http::request_context& req) -> trace_snapshot
{
    trace_snapshot snap{
        .method = std::string{req.method()},
        .path = std::string{req.path()},
    };
    if (const auto tc = cnetmod::http::tracing::context_from(req))
    {
        snap.trace_id = tc->trace_id;
        snap.span_id = tc->span_id;
    }
    const auto req_id = req.resp().get_header("X-Request-ID");
    if (!req_id.empty())
        snap.request_id = std::string{req_id};
    else if (const auto in_id = req.get_header("X-Request-ID"); !in_id.empty())
        snap.request_id = std::string{in_id};

    snap.tenant_id = std::string{cnetboot::framework::tenant::current_tenant(req)};
    if (const auto* user = req.scope().find<cnetboot::security::current_user>())
        snap.user_id = user->id;
    return snap;
}

/// Formats a single canonical trace line for console debugging and log correlation.
[[nodiscard]] inline auto format_trace_line(const trace_snapshot& snap,
    int status_code, std::int64_t elapsed_us) -> std::string
{
    return std::format(
        "[TRACE] trace_id={} span_id={} req_id={} tenant={} user={} {} {} status={} elapsed_us={}",
        snap.trace_id.empty() ? "-" : snap.trace_id,
        snap.span_id.empty() ? "-" : snap.span_id,
        snap.request_id.empty() ? "-" : snap.request_id,
        snap.tenant_id.empty() ? "-" : snap.tenant_id,
        snap.user_id,
        snap.method,
        snap.path,
        status_code,
        elapsed_us);
}

/// Correlates W3C trace, X-Request-ID, tenant, and user into one console log line per request.
/// When `verbose` is true (CNETBOOT_TRACE_DEBUG=1), logs every request at INFO level for
/// effortless local testing; otherwise logs only slow (>= 500ms) or 5xx responses at WARN level.
[[nodiscard]] inline auto trace_debug_middleware(bool verbose,
    std::int64_t slow_request_ms = 500) -> cnetmod::http::middleware_fn
{
    return [verbose, slow_us = slow_request_ms * 1000](
               cnetmod::http::request_context& req,
               cnetmod::http::next_fn next) -> cnetmod::task<void>
    {
        const auto started = std::chrono::steady_clock::now();
        co_await next();
        const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();
        const int status = req.resp().status_code();
        if (verbose)
        {
            const auto line = format_trace_line(extract_trace_snapshot(req), status, elapsed_us);
            logger::info{"{}", line};
        }
        else if (status >= 500 || elapsed_us >= slow_us)
        {
            const auto line = format_trace_line(extract_trace_snapshot(req), status, elapsed_us);
            logger::warn{"{}", line};
        }
    };
}

} // namespace cnetboot::framework::web
