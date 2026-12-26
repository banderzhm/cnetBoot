module cnetboot.framework.health.readiness_probe;

import std;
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
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

} // namespace

auto readiness_report::to_json() const -> std::string
{
    std::string out = std::format(
        "{{\"status\":\"{}\",\"checks\":[", ready ? "UP" : "DOWN");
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

void readiness_aggregator::add_check(
    std::string name, bool required, probe_check_fn check)
{
    std::scoped_lock guard{mutex_};
    checks_.push_back(entry{
        .name = std::move(name),
        .required = required,
        .check = std::move(check),
    });
}

auto readiness_aggregator::evaluate() const -> cnetmod::task<readiness_report>
{
    std::vector<entry> snapshot;
    {
        std::scoped_lock guard{mutex_};
        snapshot = checks_;
    }

    readiness_report report{.ready = true};
    report.checks.reserve(snapshot.size());

    for (const auto& item : snapshot)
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
            std::chrono::steady_clock::now() - started).count();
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

auto liveness_handler() -> cnetmod::http::handler_fn
{
    return [](cnetmod::http::request_context& request) -> cnetmod::task<void>
    {
        request.resp()
            .set_status(cnetmod::http::status::ok)
            .set_header("Content-Type", "application/json")
            .set_body(std::string_view{
                "{\"status\":\"UP\",\"version\":\"" CNETBOOT_VERSION_STR
                "\",\"git_sha\":\"" CNETBOOT_GIT_SHA_STR "\"}"});
        co_return;
    };
}

auto readiness_handler(std::shared_ptr<readiness_aggregator> aggregator)
    -> cnetmod::http::handler_fn
{
    return [agg = std::move(aggregator)](
               cnetmod::http::request_context& request) -> cnetmod::task<void>
    {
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
            .set_status(report.ready
                    ? cnetmod::http::status::ok
                    : cnetmod::http::status::service_unavailable)
            .set_header("Content-Type", "application/json")
            .set_body(report.to_json());
    };
}

} // namespace cnetboot::framework::health
