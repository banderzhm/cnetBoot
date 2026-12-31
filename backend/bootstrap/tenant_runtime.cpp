module cnetboot.bootstrap.tenant;

import std;
import cnetmod.application;
import cnetmod.core.log;
import cnetmod.coro.cancel;
import cnetmod.coro.task;
import cnetboot.framework.health.readiness_probe;
import cnetboot.framework.mq.message_queue;
import cnetboot.framework.outbox;
import cnetboot.framework.saas.access_scope;
import cnetboot.framework.saas.graceful_drain;
import cnetboot.framework.saas.mysql_store;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.scheduler.job_scheduler;
import cnetboot.framework.security.secret_vault;
import cnetboot.framework.storage.object_storage;
import cnetboot.tenant.domain.tenant_record;
import cnetboot.tenant.mapper.api_key_mapper;
import cnetboot.tenant.mapper.invite_mapper;
import cnetboot.tenant.mapper.webhook_mapper;
import cnetboot.tenant.mapper.tenant_snapshot_mapper;
import cnetboot.tenant.service.webhook_service;
import cnetboot.tenant.service.tenant_hydrator;
import cnetboot.tenant.service.webhook_resource_store;

namespace cnetboot::bootstrap {
namespace {

namespace app = cnetmod::application;
namespace saas = cnetboot::framework::saas;
namespace tenant_mod = cnetboot::tenant;

} // namespace

auto tenant_module::configure_jobs(app::composition_context& context) -> std::expected<void, std::string>
{
    auto& di = context.components;
    auto storage = di.shared<cnetboot::framework::storage::object_storage>();
    const auto& webhooks = webhooks_;
    const auto& capsules = capsules_;
    const auto& drain = drain_;
    // Wire outbox relay wildcard handler:
    // - mq.backend == "outbox": dispatch directly to signed tenant webhooks.
    // - mq.backend != "outbox" (e.g. redis_stream): publish to MQ for consumer-group fan-out.
    if (auto relay = di.shared<cnetboot::framework::outbox::outbox_relay>())
    {
        const bool publish_to_mq = (mq_ != nullptr && mq_options_.backend != "outbox");
        relay->register_handler(
            "*",
            [webhooks, capsules, mq = mq_, publish_to_mq](
                const cnetboot::framework::outbox::outbox_event& ev)
                -> cnetmod::task<std::expected<void, std::string>> {
                if (publish_to_mq)
                {
                    const auto pub = co_await mq->publish({
                        .topic = "events",
                        .tenant_id = ev.tenant_id,
                        .event_type = ev.event_type,
                        .payload_json = ev.payload_json,
                        .outbox_id = ev.id,
                    });
                    if (!pub)
                        co_return std::unexpected{pub.error()};
                    co_return {};
                }
                const auto scope = saas::tenant_scope_issuer::issue_from_store(*capsules, ev.tenant_id);
                if (!scope)
                    co_return std::unexpected{"webhook tenant scope unavailable"};
                const auto delivery =
                    co_await webhooks->dispatch_report(*scope, ev.event_type, ev.payload_json, ev.id);
                if (!delivery.complete())
                    co_return std::unexpected{"webhook delivery incomplete"};
                co_return {};
            });
    }

    // Wire graceful drain state into /health/ready so load balancers stop routing on SIGTERM.
    if (auto readiness = di.shared<cnetboot::framework::health::readiness_aggregator>())
    {
        readiness->add_check(
            "drain",
            true,
            [drain]() -> cnetmod::task<cnetboot::framework::health::probe_check_result> {
                if (drain->draining())
                {
                    co_return cnetboot::framework::health::probe_check_result{
                        .name = "drain",
                        .healthy = false,
                        .detail = "server is draining in-flight requests",
                    };
                }
                co_return cnetboot::framework::health::probe_check_result{
                    .name = "drain",
                    .healthy = true,
                    .detail = "accepting traffic",
                };
            });
    }

    if (auto scheduler = di.shared<cnetboot::framework::scheduler::distributed_job_scheduler>();
        scheduler && storage)
    {
        if (auto reg = scheduler->register_job({
                .name = "multipart-gc",
                .interval = std::chrono::hours{1},
                .lock_ttl = std::chrono::minutes{5},
                .handler = [store = storage]() -> cnetmod::task<std::expected<void, std::string>> {
                    const auto purged = co_await store->purge_expired_multiparts(std::chrono::hours{24});
                    if (!purged)
                        co_return std::unexpected{"multipart-gc failed"};
                    if (*purged > 0U)
                    {
                        logger::info{"cnetboot: multipart-gc purged {} expired staging upload(s)", *purged};
                    }
                    co_return {};
                },
            });
            !reg)
        {
            return std::unexpected{reg.error()};
        }
    }
    return {};
}

auto tenant_module::on_started(app::application_runtime& runtime)
    -> cnetmod::task<std::expected<void, std::error_code>>
{
    if (capsule_sync_)
    {
        const auto synced = co_await capsule_sync_->sync_once();
        if (synced)
        {
            logger::info{"cnetboot: synchronized {} tenant capsule(s) from MySQL", *synced};
        }
        else
        {
            logger::warn{"cnetboot: initial tenant capsule sync skipped: {}", synced.error()};
        }

        auto sync = capsule_sync_;
        auto& exec = runtime.executor();
        const auto spawned = runtime.spawn_managed(
            "cnetboot-tenant-capsule-sync",
            [sync, &exec](
                cnetmod::cancel_token& token) -> cnetmod::task<std::expected<void, std::error_code>> {
                while (!token.is_cancelled())
                {
                    if (!co_await exec.sleep(std::chrono::seconds{60}, token))
                        break;
                    if (const auto count = co_await sync->sync_once(); !count)
                    {
                        logger::warn{
                            "cnetboot: tenant capsule refresh failed (retaining snapshot): {}",
                            count.error()
                        };
                    }
                }
                co_return std::expected<void, std::error_code>{};
            });
        if (!spawned)
        {
            logger::error{
                "cnetboot: failed to start tenant-capsule-sync task: {}",
                spawned.error().message()
            };
            co_return std::unexpected{spawned.error()};
        }
    }

    // Hydrate tenant control-plane state (API keys, webhooks, invites) from MySQL on cold start.
    if (snapshot_reader_)
    {
        const auto hydrated = co_await tenant_mod::hydrate_tenant_control_plane({
            .source = snapshot_reader_,
            .capsules = capsules_,
            .api_keys = api_keys_,
            .webhooks = webhooks_,
            .webhook_store = webhook_store_,
            .workspaces = workspaces_,
            .vault = vault_,
        });
        logger::info{
            "cnetboot: hydrated tenant control plane from MySQL (api_keys={} webhooks={} invites={})",
            hydrated.api_keys,
            hydrated.webhooks,
            hydrated.invites
        };
        for (const auto& w : hydrated.warnings)
            logger::warn{"cnetboot: {}", w};
    }

    // Start distributed MQ consumer worker when mq.backend != "outbox".
    if (mq_ && mq_options_.backend != "outbox" && webhooks_ && capsules_)
    {
        auto mq = mq_;
        auto webhooks = webhooks_;
        auto capsules = capsules_;
        const auto batch_size = static_cast<std::size_t>(mq_options_.batch_size);
        auto& exec = runtime.executor();
        const auto spawned = runtime.spawn_managed(
            "cnetboot-mq-consumer",
            [mq, webhooks, capsules, batch_size, &exec](
                cnetmod::cancel_token& token) -> cnetmod::task<std::expected<void, std::error_code>> {
                while (!token.is_cancelled())
                {
                    const auto consumed = co_await mq->consume_batch(
                        "events",
                        batch_size,
                        [webhooks, capsules](const cnetboot::framework::mq::mq_message& msg)
                            -> cnetmod::task<std::expected<void, std::string>> {
                            const auto scope = saas::tenant_scope_issuer::issue_from_store(
                                *capsules,
                                msg.tenant_id);
                            if (!scope)
                                co_return std::unexpected{"webhook tenant scope unavailable"};
                            const auto delivery = co_await webhooks->dispatch_report(
                                *scope,
                                msg.event_type,
                                msg.payload_json,
                                msg.outbox_id);
                            if (!delivery.complete())
                                co_return std::unexpected{"webhook delivery incomplete"};
                            co_return {};
                        });
                    if (!consumed)
                        logger::warn{"cnetboot: mq-consumer error: {}", consumed.error()};
                    if (!co_await exec.sleep(std::chrono::milliseconds{500}, token))
                        break;
                }
                co_return std::expected<void, std::error_code>{};
            });
        if (!spawned)
        {
            logger::error{"cnetboot: failed to start mq-consumer task: {}", spawned.error().message()};
            co_return std::unexpected{spawned.error()};
        }
    }
    co_return std::expected<void, std::error_code>{};
}

auto tenant_module::on_stopping(app::application_runtime&) -> cnetmod::task<void>
{
    if (drain_)
    {
        drain_->begin_drain();
        const bool drained = co_await drain_->wait_drained(std::chrono::seconds{10});
        logger::info{"cnetboot: graceful drain completed={}", drained};
    }
    co_return;
}

} // namespace cnetboot::bootstrap
