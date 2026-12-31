
module cnetboot.framework.saas.event_spine;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetmod.coro.task;
import cnetboot.framework.time;
import cnetboot.framework.saas.tenant_capsule;

namespace cnetboot::framework::saas {
namespace {

using cnetboot::framework::now_ms;

[[nodiscard]] auto topic_matches(std::string_view pattern, std::string_view topic) noexcept -> bool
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
    reactors_.update([&](auto& next) { next.push_back(reactor); });
}

auto event_spine::publish(const tenant_scope& scope, tenant_event event) -> cnetmod::task<fanout_report>
{
    event.tenant_id = std::string{scope.tenant_id()};
    if (event.event_id.empty())
        event.event_id = std::format(
            "evt-{}-{}",
            event.tenant_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    if (event.occurred_at_ms == 0)
        event.occurred_at_ms = now_ms();

    std::vector<event_reactor> matched;
    {
        const auto reactors = reactors_.read();
        for (const auto& reactor : *reactors)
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

} // namespace cnetboot::framework::saas
