module cnetboot.bootstrap.kernel;

import std;
import cnetboot.framework.health.readiness_probe;
import cnetmod.application;
import cnetmod.json;
import cnetboot.framework.web.response;
import cnetboot.framework.web.wire;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.http.middleware;
import cnetboot.framework.outbox;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.sql_debug;
import cnetboot.framework.web.outbound_http_client;
import cnetboot.framework.web.route_handler;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace health = fw::health;
namespace outbox = fw::outbox;
namespace scheduler = fw::scheduler;
namespace web = fw::web;
} // namespace

void platform_module::register_metrics(app::composition_context& context)
{
    auto& di = context.components;
    auto outbox_store = di.shared<outbox::outbox_store>();
    auto metrics = di.shared<cnetmod::metrics_collector>();
    auto drain = di.shared<fw::saas::drain_tracker>();
    auto outbound_http = di.shared<web::outbound_http_client>();
    auto scheduler_ = di.shared<scheduler::distributed_job_scheduler>();
    std::shared_ptr<web::wire::bindings> rpc_bindings;
    if (web::wire::enabled())
    {
        const auto* reflection = std::getenv("CNETBOOT_GRPC_REFLECTION");
        rpc_bindings = web::wire::install_runtime(
            context.routes,
            [drain] { return !drain || !drain->draining(); },
            reflection && std::string_view{reflection} == "1");
    }

    context.routes.get(
        "/metrics",
        [metrics,
            drain,
            outbound_http,
            rpc_bindings,
            wiring = wiring_state_,
            jobs = scheduler_,
            diagnostics = di.shared<app::options_monitor<diagnostics_options>>("diagnostics"),
            reload = di.shared<reload_stats>(),
            queue = kernel_only_ ? nullptr : outbox_store](
            cnetmod::http::request_context& req) -> cnetmod::task<void> {
            const auto settings = diagnostics->current();
            std::string body = metrics->serialize();
            body += std::format(
                "cnetboot_config_applied_total {}\ncnetboot_config_rejected_total {}\n"
                "cnetboot_config_restart_required {}\ncnetboot_slow_job_threshold_ms {}\n"
                "cnetboot_outbox_overdue_threshold_ms {}\n",
                reload->applied.load(),
                reload->rejected.load(),
                int(reload->restart_required.load()),
                settings->slow_job_ms,
                settings->outbox_overdue_ms);
            body += std::format("cnetboot_sql_debug_threshold_ms {}\n", fw::sql_debug_threshold_ms.load());
            if (wiring && wiring->billing_metrics)
                body += wiring->billing_metrics();
            if (jobs)
                for (const auto& job : jobs->stats())
                    body += std::format(
                        "cnetboot_job_runs_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_failures_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_lock_skips_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_lease_losses_total{{name=\"{}\"}} {}\n"
                        "cnetboot_job_stalled{{name=\"{}\"}} {}\n"
                        "cnetboot_job_last_duration_ms{{name=\"{}\"}} {}\n",
                        job.name,
                        job.runs,
                        job.name,
                        job.failures,
                        job.name,
                        job.skipped_locked,
                        job.name,
                        job.lease_losses,
                        job.name,
                        int(job.stalled),
                        job.name,
                        job.last_duration_ms);
            if (queue)
            {
                auto report = co_await queue->backlog(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count());
                body += std::format("cnetboot_outbox_probe_ok {}\n", report ? 1 : 0);
                if (report)
                    body += std::format(
                        "cnetboot_outbox_pending {}\ncnetboot_outbox_processing {}\n"
                        "cnetboot_outbox_dead_letters {}\ncnetboot_outbox_overdue_ms {}\n",
                        report->pending,
                        report->processing,
                        report->dead_letters,
                        report->overdue_ms);
            }
            if (rpc_bindings)
                body += web::wire::prometheus(*rpc_bindings);
            body += health::render_runtime_prometheus_metrics({
                .in_flight_requests = drain ? drain->in_flight() : 0U,
                .draining = drain ? drain->draining() : false,
                .outbound_idle_connections = outbound_http ? outbound_http->idle_connections() : 0U,
            });
            req.resp()
                .set_status(cnetmod::http::status::ok)
                .set_header("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
                .set_body(std::move(body));
            co_return;
        },
        web::anonymous());
}

} // namespace cnetboot::bootstrap
