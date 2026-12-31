module cnetboot.bootstrap.kernel;

import std;
import cnetmod.application;
import cnetmod.json;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.response;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetmod.protocol.mysql;
import cnetboot.framework.error;
import cnetboot.framework.feature_flags;
import cnetboot.framework.feature_flags.mysql;
import cnetboot.framework.migration;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.route_handler;
import cnetboot.framework.web.ts_sdk_emitter;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace flags = fw::feature_flags;
namespace migration = fw::migration;
namespace outbox = fw::outbox;
namespace scheduler = fw::scheduler;
namespace web = fw::web;
} // namespace

static void register_openapi(
    cnetmod::http::router& routes,
    const std::shared_ptr<web::openapi_builder>& openapi)
{
    web::api_router api{routes, openapi};
    api.raw_get(
        {
            .path = "/openapi.json",
            .summary = "Export OpenAPI 3.1 specification",
            .operation_id = "getOpenApiSpec",
            .tag = "platform",
            .is_anonymous = true,
        },
        [spec = openapi](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            web::respond_document(req, spec->build_document());
            co_return;
        });
}

void platform_module::declare_offline_contract(const offline_contract_context& context) const
{
    if (!kernel_only_)
        register_openapi(context.routes, context.openapi);
}

auto platform_module::compose(app::composition_context& context) -> std::expected<void, std::string>
{
    routes_ = &context.routes;
    auto& di = context.components;
    auto openapi = di.shared<web::openapi_builder>();

    mysql_ = di.shared<app::mysql_service>(std::string{primary_data_source});
    migrator_ = di.shared<migration::schema_migrator>();
    migration_state_ = di.shared<startup_migration_state>();
    wiring_state_ = di.shared<durable_wiring_state>();
    auto scheduler_ = di.shared<scheduler::distributed_job_scheduler>();
    flag_loader_ = di.shared<flags::mysql_feature_flag_loader>();
    // Resolve the configured backend at startup. The container owns its lifetime.
    (void)di.shared<fw::mq::message_queue>();
    if (!kernel_only_)
    {
        auto outbox_relay = di.shared<outbox::outbox_relay>();
        if (auto reg = scheduler_->register_job({
                .name = "outbox-relay",
                .interval = std::chrono::milliseconds{2000},
                .lock_ttl = std::chrono::milliseconds{15000},
                .run_immediately = true,
                .guarded_handler = [relay = outbox_relay](scheduler::job_context job)
                    -> cnetmod::task<std::expected<void, std::string>> {
                    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                                            .count();
                    const auto rep = co_await relay->poll_once(now_ms, job.cancellation);
                    if (!rep)
                        co_return std::unexpected{rep.error()};
                    co_return {};
                },
            });
            !reg)
        {
            return std::unexpected{reg.error()};
        }
    }

    register_metrics(context);
    register_health(context);
    if (!kernel_only_)
    {
        register_openapi(context.routes, openapi);
        context.routes.get(
            "/openapi/client.ts",
            [openapi](cnetmod::http::request_context& req) -> cnetmod::task<void> {
                req.text(cnetmod::http::status::ok, web::emit_typescript_sdk(*openapi));
                req.resp().set_header("Content-Type", "text/typescript; charset=utf-8");
                co_return;
            },
            web::anonymous());

        context.routes.get(
            "/docs",
            [openapi](cnetmod::http::request_context& req) -> cnetmod::task<void> {
                req.text(
                    cnetmod::http::status::ok,
                    web::render_docs_html(openapi->info().title, "/openapi.json"));
                req.resp().set_header("Content-Type", "text/html; charset=utf-8");
                co_return;
            },
            web::anonymous());

        context.routes.on_unmatched(
            [](cnetmod::http::request_context& req,
                const cnetmod::http::unmatched_request& unmatched) -> cnetmod::task<void> {
                const auto code = unmatched.status == cnetmod::http::status::method_not_allowed
                    ? fw::error::error_code::request_method_not_allowed
                    : fw::error::error_code::request_not_found;
                web::respond_error(req, code);
                co_return;
            });
    }

    register_middleware(context);
    return {};
}

} // namespace cnetboot::bootstrap
