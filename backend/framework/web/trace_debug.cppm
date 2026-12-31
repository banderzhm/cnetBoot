/**
 * @brief Request-scoped trace debug logger correlating W3C traceparent,
 *        X-Request-ID, tenant_id, user_id, sequential step numbers (#0..#N),
 *        incoming request body, interleaved SQL/service steps, and outgoing response body.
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

/**
 * @brief Per-request sequential debug journal bound to request_context::scope().
 *
 * Assigns a globally monotonic request number (`REQ#0001`) and per-request
 * monotonic step numbers (`[0]` incoming request, `[1..N-1]` interleaved SQL /
 * service steps, `[N]` outgoing response) so concurrent logs remain trivial to read.
 */
class request_debug_journal
{
public:
    request_debug_journal(
        std::uint64_t request_seq,
        bool verbose,
        std::size_t max_body_bytes = 1024) noexcept
        : request_seq_{request_seq},
          verbose_{verbose},
          max_body_bytes_{max_body_bytes}
    {}

    [[nodiscard]] auto request_seq() const noexcept -> std::uint64_t
    {
        return request_seq_;
    }
    [[nodiscard]] auto verbose() const noexcept -> bool
    {
        return verbose_;
    }
    [[nodiscard]] auto next_step() const noexcept -> std::uint32_t
    {
        return step_seq_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] auto max_body_bytes() const noexcept -> std::size_t
    {
        return max_body_bytes_;
    }

    /// Formats a step line and optionally records it in memory (useful for tests/diagnostics).
    [[nodiscard]] auto format_step(
        std::string_view kind,
        std::string_view detail,
        std::int64_t elapsed_us = -1) const -> std::string
    {
        const auto step = next_step();
        std::string line = elapsed_us >= 0
            ? std::format("[REQ#{:04}][{}] {} ({} us) {}", request_seq_, step, kind, elapsed_us, detail)
            : std::format("[REQ#{:04}][{}] {} {}", request_seq_, step, kind, detail);
        if (capture_lines_)
        {
            auto entry = std::make_shared<captured_line>(line, std::atomic_load(&lines_));
            while (!std::atomic_compare_exchange_weak(&lines_, &entry->previous, entry))
            {}
        }
        return line;
    }

    void enable_capture(bool on = true) noexcept
    {
        capture_lines_ = on;
    }

    [[nodiscard]] auto captured_lines() const -> std::vector<std::string>
    {
        std::vector<std::string> result;
        for (auto entry = std::atomic_load(&lines_); entry; entry = entry->previous)
            result.push_back(entry->text);
        std::ranges::reverse(result);
        return result;
    }

private:
    std::uint64_t request_seq_{};
    bool verbose_{false};
    std::size_t max_body_bytes_{1024};
    mutable std::atomic<std::uint32_t> step_seq_{0};
    std::atomic_bool capture_lines_{false};
    struct captured_line
    {
        std::string text;
        std::shared_ptr<captured_line> previous;
    };
    mutable std::shared_ptr<captured_line> lines_;
};

/// Redacts sensitive JSON string values (password/secret/token/apiKey) and truncates long payloads.
[[nodiscard]] inline auto sanitize_debug_payload(std::string_view body, std::size_t max_bytes = 1024)
    -> std::string
{
    if (body.empty())
        return "<empty>";

    std::string out{body.substr(0, std::min(body.size(), max_bytes))};
    static constexpr std::array<std::string_view, 5>
        sensitive_keys{"\"password\"", "\"secret\"", "\"token\"", "\"accessToken\"", "\"apiKey\""};
    for (const auto key : sensitive_keys)
    {
        std::size_t pos = 0;
        while ((pos = out.find(key, pos)) != std::string::npos)
        {
            const auto colon = out.find(':', pos + key.size());
            if (colon == std::string::npos)
                break;
            const auto open_q = out.find('"', colon + 1);
            if (open_q == std::string::npos)
                break;
            const auto close_q = out.find('"', open_q + 1);
            if (close_q == std::string::npos)
                break;
            out.replace(open_q + 1, close_q - open_q - 1, "***");
            pos = open_q + 5;
        }
    }
    if (body.size() > max_bytes)
        out.append("...(truncated)");
    return out;
}

/// Extracts all active correlation fields from a live request_context.
[[nodiscard]] inline auto extract_trace_snapshot(cnetmod::http::request_context& req) -> trace_snapshot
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
[[nodiscard]] inline auto format_trace_line(
    const trace_snapshot& snap,
    int status_code,
    std::int64_t elapsed_us) -> std::string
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

/// Logs an interleaved numbered step (e.g. "SQL", "CACHE", "LLM") under the active request journal.
inline void log_request_step(
    cnetmod::http::request_context& req,
    std::string_view kind,
    std::string_view detail,
    std::int64_t elapsed_us = -1)
{
    auto* journal = req.scope().find<request_debug_journal>();
    if (journal == nullptr || !journal->verbose())
        return;
    const auto line = journal->format_step(kind, detail, elapsed_us);
    logger::info{"{}", line};
}

/// Correlates W3C trace, X-Request-ID, tenant, user, incoming request body,
/// interleaved SQL/service steps, and outgoing response body with sequential numbering.
/// When `verbose` is true (CNETBOOT_TRACE_DEBUG=1), prints a clear numbered timeline:
///   [REQ#0001][0] >>> POST /api/v1/... | trace=... req=... tenant=... | body={...}
///   [REQ#0001][1] SQL (420 us) SELECT ...
///   [REQ#0001][2] <<< 200 (1240 us) | body={...}
/// When `verbose` is false, stays zero-noise and only warns on 5xx or slow (>= slow_request_ms) requests.
[[nodiscard]] inline auto trace_debug_middleware(
    bool verbose,
    std::int64_t slow_request_ms = 500,
    std::size_t max_body_bytes = 1024) -> cnetmod::http::middleware_fn
{
    auto counter = std::make_shared<std::atomic<std::uint64_t>>(0);
    return [verbose, slow_us = slow_request_ms * 1000, max_body_bytes, counter = std::move(counter)](
               cnetmod::http::request_context& req,
               cnetmod::http::next_fn next) -> cnetmod::task<void> {
        const auto started = std::chrono::steady_clock::now();
        std::shared_ptr<request_debug_journal> journal;

        const bool hide_body = req.has_body_stream() ||
            req.get_header("Content-Type").starts_with("application/grpc") ||
            req.get_header("Content-Type").starts_with("application/x-protobuf");
        if (verbose)
        {
            const auto seq = counter->fetch_add(1, std::memory_order_relaxed) + 1;
            journal = std::make_shared<request_debug_journal>(seq, true, max_body_bytes);
            req.scope().bind(journal);

            const auto snap = extract_trace_snapshot(req);
            const auto in_detail = std::format(
                "{} {} | trace={} req={} tenant={} user={} | body={}",
                snap.method,
                snap.path,
                snap.trace_id.empty() ? "-" : snap.trace_id,
                snap.request_id.empty() ? "-" : snap.request_id,
                snap.tenant_id.empty() ? "-" : snap.tenant_id,
                snap.user_id,
                hide_body ? std::string{"[omitted]"} : sanitize_debug_payload(req.body(), max_body_bytes));
            logger::info{"{}", journal->format_step(">>>", in_detail)};
        }

        co_await next();

        const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started)
                                    .count();
        const int status = req.resp().status_code();

        if (verbose && journal)
        {
            const auto out_detail = std::format(
                "{} | body={}",
                status,
                hide_body ? std::string{"[omitted]"}
                          : sanitize_debug_payload(req.resp().body(), max_body_bytes));
            logger::info{"{}", journal->format_step("<<<", out_detail, elapsed_us)};
        }
        else if (status >= 500 || elapsed_us >= slow_us)
        {
            const auto line = format_trace_line(extract_trace_snapshot(req), status, elapsed_us);
            logger::warn{"{}", line};
        }
    };
}

} // namespace cnetboot::framework::web
