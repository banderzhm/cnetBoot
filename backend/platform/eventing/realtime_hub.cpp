
module cnetboot.framework.saas.realtime_hub;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

namespace cnetboot::framework::saas {

realtime_hub::realtime_hub(cluster_broadcast_fn cluster_broadcast) noexcept
    : cluster_broadcast_{std::move(cluster_broadcast)}
{
}

auto realtime_hub::subscribe(const tenant_scope& scope, std::string channel,
    realtime_subscriber_fn callback) -> cnetmod::task<subscription_handle>
{
    auto entry = std::make_shared<subscriber_entry>();
    entry->tenant_id = scope.tenant_id();
    entry->channel = std::move(channel);
    entry->callback = std::move(callback);
    co_await state_.lock();
    cnetmod::async_unique_lock_guard access{state_, std::adopt_lock};
    if (subscribers_.size() >= sweep_at_)
    {
        std::erase_if(subscribers_, [](const auto& weak) {
            const auto item = weak.lock();
            return !item || !item->active.load();
        });
        sweep_at_ = std::max<std::size_t>(64, subscribers_.size() * 2);
    }
    subscribers_.push_back(entry);
    co_return subscription_handle{std::move(entry)};
}

auto realtime_hub::deliver_local(const realtime_message& message)
    -> cnetmod::task<std::size_t>
{
    std::vector<std::weak_ptr<subscriber_entry>> matched;
    {
        co_await state_.lock_shared();
        cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
        for (const auto& weak : subscribers_)
        {
            auto sub = weak.lock();
            if (sub && sub->active && sub->tenant_id == message.tenant_id &&
                (sub->channel == "*" || sub->channel == message.channel))
                matched.push_back(weak);
        }
    }

    std::size_t delivered = 0;
    for (const auto& weak : matched)
    {
        auto sub = weak.lock();
        if (!sub || !sub->active) continue;
        auto callback = sub->callback;
        sub.reset();
        if (callback && co_await callback(message))
            ++delivered;
        else if (auto failed = weak.lock())
            failed->active = false;
    }
    co_return delivered;
}

auto realtime_hub::publish_local(const tenant_scope& scope, std::string channel,
    std::string event_type, std::string payload_json) -> cnetmod::task<std::size_t>
{
    realtime_message msg{
        .tenant_id = std::string{scope.tenant_id()},
        .channel = std::move(channel),
        .event_type = std::move(event_type),
        .payload_json = std::move(payload_json),
        .sequence = next_seq_.fetch_add(1, std::memory_order_relaxed) + 1,
    };
    const auto delivered = co_await deliver_local(msg);
    if (cluster_broadcast_)
        co_await cluster_broadcast_(msg);
    co_return delivered;
}

auto realtime_hub::ingest_remote(const realtime_message& message)
    -> cnetmod::task<std::size_t>
{
    co_return co_await deliver_local(message);
}

auto realtime_hub::subscriber_count(std::string_view tenant_id) const -> cnetmod::task<std::size_t>
{
    co_await state_.lock_shared();
    cnetmod::async_shared_lock_guard access{state_, std::adopt_lock};
    co_return static_cast<std::size_t>(std::ranges::count_if(subscribers_,
        [tenant_id](const auto& weak) {
            auto entry = weak.lock();
            return entry && entry->active && entry->tenant_id == tenant_id;
        }));
}

auto make_realtime_reactor(realtime_hub& hub, std::string channel,
    std::string topic_pattern) -> event_reactor
{
    return event_reactor{
        .name = "realtime_hub",
        .topic_pattern = std::move(topic_pattern),
        .handler = [&hub, channel = std::move(channel)](
            const tenant_event& ev) -> cnetmod::task<bool>
        {
            realtime_message msg{
                .tenant_id = ev.tenant_id,
                .channel = channel,
                .event_type = ev.event_type,
                .payload_json = ev.payload_json,
            };
            (void)co_await hub.ingest_remote(msg);
            co_return true;
        },
    };
}

} // namespace cnetboot::framework::saas
