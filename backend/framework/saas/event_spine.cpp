
module cnetboot.framework.saas.event_spine;

import std;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.api_key_webhook;

namespace cnetboot::framework::saas {
namespace {

[[nodiscard]] auto now_ms_clock() noexcept -> std::int64_t
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

[[nodiscard]] auto topic_matches(std::string_view pattern, std::string_view topic) noexcept
    -> bool
{
    if (pattern == "*")
        return true;
    if (pattern.ends_with(".*"))
    {
        const auto prefix = pattern.substr(0, pattern.size() - 1); // keep trailing '.'
        return topic.starts_with(prefix);
    }
    return pattern == topic;
}

} // namespace

void event_spine::add_reactor(event_reactor reactor)
{
    if (reactor.name.empty() || !reactor.handler)
        return;
    std::unique_lock lock{mutex_};
    reactors_.push_back(std::move(reactor));
}

auto event_spine::publish(const tenant_scope& scope, tenant_event event)
    -> cnetmod::task<fanout_report>
{
    event.tenant_id = std::string{scope.tenant_id()};
    if (event.event_id.empty())
        event.event_id = std::format("evt-{}-{}", event.tenant_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    if (event.occurred_at_ms == 0)
        event.occurred_at_ms = now_ms_clock();

    std::vector<event_reactor> matched;
    {
        std::shared_lock lock{mutex_};
        for (const auto& reactor : reactors_)
            if (topic_matches(reactor.topic_pattern, event.event_type))
                matched.push_back(reactor);
    }

    fanout_report report{.matched_reactors = matched.size()};
    for (const auto& reactor : matched)
    {
        if (co_await reactor.handler(event))
            ++report.succeeded;
        else
            report.failed_reactors.push_back(reactor.name);
    }
    co_return report;
}

auto make_webhook_reactor(webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules, std::string topic_pattern) -> event_reactor
{
    return event_reactor{
        .name = "signed_webhooks",
        .topic_pattern = std::move(topic_pattern),
        .handler = [&dispatcher, &capsules](const tenant_event& event) -> cnetmod::task<bool>
        {
            const auto scope = tenant_scope_issuer::issue_from_store(capsules, event.tenant_id);
            if (!scope)
                co_return true;
            (void)co_await dispatcher.dispatch(*scope, event.event_type, event.payload_json);
            co_return true;
        },
    };
}

} // namespace cnetboot::framework::saas
