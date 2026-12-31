module cnetboot.framework.health.readiness_probe;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetmod.protocol.http;

namespace cnetboot::framework::health {
namespace {

[[nodiscard]] auto escape_json(std::string_view text) -> std::string
{
    std::string out;
    out.reserve(text.size());
    for (const char ch : text)
    {
        switch (ch)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out.push_back(ch);
                break;
        }
    }
    return out;
}

} // namespace

auto readiness_report::to_json() const -> std::string
{
    std::string out = std::format("{{\"status\":\"{}\",\"checks\":[", ready ? "UP" : "DOWN");
    for (std::size_t i = 0; i < checks.size(); ++i)
    {
        if (i != 0U)
            out.push_back(',');
        const auto& c = checks[i];
        out += std::format(
            "{{\"name\":\"{}\",\"status\":\"{}\",\"required\":{},\"latency_ms\":{},\"detail\":\"{}\"}}",
            escape_json(c.name),
            c.healthy ? "UP" : "DOWN",
            c.required ? "true" : "false",
            c.latency_ms,
            escape_json(c.detail));
    }
    out += "]}";
    return out;
}

void readiness_aggregator::add_check(std::string name, bool required, probe_check_fn check)
{
    entry added{std::move(name), required, std::move(check)};
    checks_.update([&](auto& next) { next.push_back(added); });
}

auto readiness_aggregator::evaluate() const -> cnetmod::task<readiness_report>
{
    const auto snapshot = checks_.read();
    readiness_report report{.ready = true};
    report.checks.reserve(snapshot->size());

    for (const auto& item : *snapshot)
    {
        const auto started = std::chrono::steady_clock::now();
        probe_check_result res{.name = item.name, .healthy = false, .required = item.required};
        try
        {
            res = co_await item.check();
            res.name = item.name;
            res.required = item.required;
        }
        catch (const std::exception& ex)
        {
            res.healthy = false;
            res.detail = ex.what();
        }
        catch (...)
        {
            res.healthy = false;
            res.detail = "unknown probe exception";
        }
        res.latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started)
                             .count();
        if (res.required && !res.healthy)
            report.ready = false;
        report.checks.push_back(std::move(res));
    }

    co_return report;
}

#ifndef CNETBOOT_VERSION_STR
#define CNETBOOT_VERSION_STR "0.1.0"
#endif
#ifndef CNETBOOT_GIT_SHA_STR
#define CNETBOOT_GIT_SHA_STR "unknown"
#endif

namespace {

struct process_resource_sample
{
    std::uint64_t rss_bytes{0};
    std::uint64_t open_fds{0};
    std::uint64_t threads{0};
};

[[nodiscard]] auto sample_process_resources() -> process_resource_sample
{
    process_resource_sample sample;
#if defined(__linux__)
    if (std::ifstream status{"/proc/self/status"}; status.is_open())
    {
        std::string line;
        while (std::getline(status, line))
        {
            if (line.starts_with("VmRSS:"))
            {
                std::istringstream iss{line.substr(6)};
                std::uint64_t kib = 0;
                if (iss >> kib)
                    sample.rss_bytes = kib * 1024ULL;
            }
            else if (line.starts_with("Threads:"))
            {
                std::istringstream iss{line.substr(8)};
                iss >> sample.threads;
            }
        }
    }
    std::error_code ec;
    std::uint64_t fd_count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", ec))
    {
        (void)entry;
        ++fd_count;
    }
    if (!ec)
        sample.open_fds = fd_count;
#endif
    return sample;
}

} // namespace

auto render_runtime_prometheus_metrics(const runtime_metrics_snapshot& snapshot) -> std::string
{
    const auto proc = sample_process_resources();
    std::string out;
    out.reserve(1024);
    out += std::format(
        "# HELP cnetboot_build_info Build provenance metadata.\n"
        "# TYPE cnetboot_build_info gauge\n"
        "cnetboot_build_info{{version=\"{}\",git_sha=\"{}\"}} 1\n"
        "# HELP cnetboot_process_resident_memory_bytes Resident set size in bytes.\n"
        "# TYPE cnetboot_process_resident_memory_bytes gauge\n"
        "cnetboot_process_resident_memory_bytes {}\n"
        "# HELP cnetboot_process_open_fds Number of open file descriptors.\n"
        "# TYPE cnetboot_process_open_fds gauge\n"
        "cnetboot_process_open_fds {}\n"
        "# HELP cnetboot_process_threads Number of OS threads in the process.\n"
        "# TYPE cnetboot_process_threads gauge\n"
        "cnetboot_process_threads {}\n"
        "# HELP cnetboot_in_flight_requests Active in-flight HTTP requests tracked by drain guard.\n"
        "# TYPE cnetboot_in_flight_requests gauge\n"
        "cnetboot_in_flight_requests {}\n"
        "# HELP cnetboot_draining Whether the server is in graceful drain mode (1=draining, 0=serving).\n"
        "# TYPE cnetboot_draining gauge\n"
        "cnetboot_draining {}\n"
        "# HELP cnetboot_outbound_http_idle_connections Idle keep-alive connections across outbound HTTP "
        "pools.\n"
        "# TYPE cnetboot_outbound_http_idle_connections gauge\n"
        "cnetboot_outbound_http_idle_connections {}\n",
        CNETBOOT_VERSION_STR,
        CNETBOOT_GIT_SHA_STR,
        proc.rss_bytes,
        proc.open_fds,
        proc.threads,
        snapshot.in_flight_requests,
        snapshot.draining ? 1 : 0,
        snapshot.outbound_idle_connections);
    return out;
}

auto liveness_handler() -> cnetmod::http::handler_fn
{
    return [](cnetmod::http::request_context& request) -> cnetmod::task<void> {
        request.resp()
            .set_status(cnetmod::http::status::ok)
            .set_header("Content-Type", "application/json")
            .set_body(
                std::string_view{"{\"status\":\"UP\",\"version\":\"" CNETBOOT_VERSION_STR
                                 "\",\"git_sha\":\"" CNETBOOT_GIT_SHA_STR "\"}"});
        co_return;
    };
}

auto readiness_handler(std::shared_ptr<readiness_aggregator> aggregator) -> cnetmod::http::handler_fn
{
    return [agg = std::move(aggregator)](cnetmod::http::request_context& request) -> cnetmod::task<void> {
        if (!agg)
        {
            request.resp()
                .set_status(cnetmod::http::status::ok)
                .set_header("Content-Type", "application/json")
                .set_body(std::string_view{"{\"status\":\"UP\",\"checks\":[]}"});
            co_return;
        }
        const auto report = co_await agg->evaluate();
        request.resp()
            .set_status(
                report.ready ? cnetmod::http::status::ok : cnetmod::http::status::service_unavailable)
            .set_header("Content-Type", "application/json")
            .set_body(report.to_json());
    };
}

} // namespace cnetboot::framework::health
