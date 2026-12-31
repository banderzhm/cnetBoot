module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.mysql;
import cnetmod.protocol.redis;
import cnetboot.framework.health.preflight;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.migration;
import cnetboot.framework.outbox;
import cnetboot.framework.scheduler.job_scheduler;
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

void platform_module::register_health(app::composition_context& context)
{
    auto& di = context.components;
    auto readiness = di.shared<health::readiness_aggregator>();
    auto outbox_store = di.shared<outbox::outbox_store>();
    auto redis = di.shared<cnetmod::redis::redis_template>(std::string{session_cache});
    auto scheduler_ = di.shared<scheduler::distributed_job_scheduler>();
    readiness->add_check(
        "scheduler", false,
        [sched = scheduler_]() -> cnetmod::task<health::probe_check_result>
        {
            if (!sched || !sched->is_started())
            {
                co_return health::probe_check_result{
                    .healthy = true,
                    .detail = "scheduler idle",
                };
            }
            if (!sched->has_stalled_jobs())
            {
                co_return health::probe_check_result{
                    .healthy = true,
                    .detail = "all scheduled jobs active",
                };
            }
            std::string stalled_names;
            for (const auto& st : sched->stats())
            {
                if (st.stalled)
                {
                    if (!stalled_names.empty())
                        stalled_names += ", ";
                    stalled_names += st.name;
                }
            }
            co_return health::probe_check_result{
                .healthy = false,
                .detail = std::format("stalled job(s): {}", stalled_names),
            };
        });

    readiness->add_check(
        "mysql", true,
        [mysql = mysql_]() -> cnetmod::task<health::probe_check_result>
        {
            auto conn = co_await mysql->acquire();
            if (!conn)
                co_return health::probe_check_result{.healthy = false, .detail = conn.error().message()};
            const auto ping = co_await (*conn)->ping();
            co_return health::probe_check_result{
                .healthy = ping.ok(),
                .detail = ping.ok() ? "ok" : ping.error_msg,
            };
        });
    readiness->add_check(
        "migrations", true,
        [state = migration_state_]() -> cnetmod::task<health::probe_check_result>
        {
            const bool done = state->completed.load(std::memory_order_acquire);
            const auto ver = state->current_version.load(std::memory_order_acquire);
            co_return health::probe_check_result{
                .healthy = done,
                .detail = done ? std::format("v{}", ver) : std::string{"pending"},
            };
        });
    readiness->add_check(
        "redis", true,
        [redis]() -> cnetmod::task<health::probe_check_result>
        {
            const auto pong = co_await redis->get("cnetboot:health:probe");
            co_return health::probe_check_result{
                .healthy = pong.has_value(),
                .detail = pong ? "ok" : pong.error().message(),
            };
        });
    if (!kernel_only_)
    {
        readiness->add_check(
            "outbox_dlq", false,
            [store = outbox_store]() -> cnetmod::task<health::probe_check_result>
            {
                const auto dlq = co_await store->count_by_status(outbox::outbox_status::dead_letter);
                if (!dlq)
                    co_return health::probe_check_result{.healthy = false, .detail = dlq.error()};
                co_return health::probe_check_result{
                    .healthy = (*dlq == 0U),
                    .detail = std::format("dead_letter={}", *dlq),
                };
            });
    }

    context.routes.get("/health/live", health::liveness_handler(), web::anonymous());
    context.routes.get("/health/ready", health::readiness_handler(readiness), web::anonymous());
}

} // namespace cnetboot::bootstrap
