module cnetboot.bootstrap.kernel;

import std;
import cnetmod.coro.cancel;
import cnetmod.application;
import cnetmod.json;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.wire;
import cnetmod.core.log;
import cnetmod.coro.task;
import cnetmod.protocol.http;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.web.openapi;

namespace cnetboot::bootstrap {
namespace {
namespace app = cnetmod::application;
namespace fw = cnetboot::framework;
namespace web = fw::web;
} // namespace

auto host_finalizer::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    // Start unified distributed periodic job scheduler for ALL registered jobs
    // (outbox-relay, billing-maintenance, multipart-gc, and any third-party jobs).
    if (scheduler_)
    {
        auto& exec = runtime.executor();
        const auto started = scheduler_->start_all(
            [&runtime](
                std::string task_name,
                std::function<cnetmod::task<std::expected<void, std::error_code>>(cnetmod::cancel_token&)>
                    fn) { return runtime.spawn_managed(std::move(task_name), std::move(fn)); },
            [&exec](std::chrono::milliseconds delay, cnetmod::cancel_token& token) -> cnetmod::task<bool> {
                co_return (co_await exec.sleep(delay, token)).has_value();
            });
        if (!started)
        {
            logger::error{
                "cnetboot: failed to start distributed job scheduler: {}",
                started.error().message()
            };
            co_return std::unexpected{started.error()};
        }
        logger::info{"cnetboot: started {} scheduled background job(s)", *started};
    }

    co_return std::expected<void, std::error_code>{};
}

[[nodiscard]] auto build_offline_contract_bundle(
    const std::vector<std::shared_ptr<cnetboot_module>>& catalog,
    const bootstrap_options& options) -> offline_contract_bundle
{
    offline_contract_bundle bundle;
    bundle.openapi = std::make_shared<web::openapi_builder>(
        web::openapi_info{.title = options.api_title, .version = options.api_version});

    const offline_contract_context ctx{
        .routes = bundle.routes,
        .openapi = bundle.openapi,
        .capsules = std::make_shared<fw::saas::tenant_capsule_store>(),
        .workspaces = std::make_shared<fw::saas::workspace_directory>(),
    };
    for (const auto& mod : catalog)
        mod->declare_offline_contract(ctx);
    if (options.native)
        options.native->describe(ctx);
    return bundle;
}

void register_modules(
    app::application_builder& builder,
    std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options)
{
    for (const auto& mod : catalog)
        builder.add_module(mod);
    if (options.native)
        options.native->install(builder);

    auto finalizer = std::make_shared<host_finalizer>();
    finalizer->verify = [catalog = std::move(catalog), options](
                            const cnetmod::http::router& routes,
                            const web::openapi_builder& live) -> std::expected<void, std::string> {
        const auto offline = build_offline_contract_bundle(catalog, options);
        if (web::wire::export_proto(routes) != web::wire::export_proto(offline.routes))
            return std::unexpected{"Live RPC methods differ from the offline Protobuf contract"};
        const auto expected = cnetmod::json::write_document(offline.openapi->build_document());
        const auto actual = cnetmod::json::write_document(live.build_document());
        if (!expected || !actual || *expected != *actual)
            return std::unexpected{"Live OpenAPI schema differs from the offline contract"};
        return {};
    };
    builder.add_module(std::move(finalizer));
}

auto run_catalog(
    std::string configuration_file,
    std::vector<std::shared_ptr<cnetboot_module>> catalog,
    const bootstrap_options& options) -> int
{
    auto builder = app::application_builder{options.app_name}
                       .configuration_file(configuration_file)
                       .enable_auto_configuration();
    register_modules(builder, std::move(catalog), options);
    auto host = builder.build();
    if (!host)
    {
        logger::critical{"{}: application build failed: {}", options.app_name, host.error().describe()};
        return 1;
    }
    auto watcher = watch_configuration(*host, configuration_file);
    if (const auto served = host->run(); !served)
    {
        logger::critical{"{}: application run failed: {}", options.app_name, served.error().message()};
        return 1;
    }
    return 0;
}

} // namespace cnetboot::bootstrap
