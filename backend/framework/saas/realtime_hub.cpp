
module cnetboot.framework.saas.realtime_hub;

import std;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

namespace cnetboot::framework::saas {

realtime_hub::subscription_handle::subscription_handle(realtime_hub* hub,
    std::uint64_t id) noexcept
    : hub_{hub},
      id_{id}
{
}

realtime_hub::subscription_handle::subscription_handle(
    subscription_handle&& other) noexcept
    : hub_{std::exchange(other.hub_, nullptr)},
      id_{std::exchange(other.id_, 0)}
{
}

auto realtime_hub::subscription_handle::operator=(
    subscription_handle&& other) noexcept -> subscription_handle&
{
    if (this != &other)
    {
        if (hub_ != nullptr && id_ != 0)
            hub_->unsubscribe(id_);
        hub_ = std::exchange(other.hub_, nullptr);
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

realtime_hub::subscription_handle::~subscription_handle()
{
    if (hub_ != nullptr && id_ != 0)
        hub_->unsubscribe(id_);
}

realtime_hub::realtime_hub(cluster_broadcast_fn cluster_broadcast) noexcept
    : cluster_broadcast_{std::move(cluster_broadcast)}
{
}

auto realtime_hub::subscribe(const tenant_scope& scope, std::string channel,
    realtime_subscriber_fn callback) -> subscription_handle
{
    const auto id = next_sub_id_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::unique_lock lock{mutex_};
    subscribers_.push_back(subscriber_entry{
        .id = id,
        .tenant_id = std::string{scope.tenant_id()},
        .channel = std::move(channel),
        .callback = std::move(callback),
    });
    return subscription_handle{this, id};
}

void realtime_hub::unsubscribe(std::uint64_t id) noexcept
{
    std::unique_lock lock{mutex_};
    std::erase_if(subscribers_,
        [id](const subscriber_entry& entry) noexcept { return entry.id == id; });
}

auto realtime_hub::deliver_local(const realtime_message& message)
    -> cnetmod::task<std::size_t>
{
    std::vector<subscriber_entry> matched;
    {
        std::shared_lock lock{mutex_};
        for (const auto& sub : subscribers_)
        {
            if (sub.tenant_id == message.tenant_id &&
                (sub.channel == "*" || sub.channel == message.channel))
                matched.push_back(sub);
        }
    }

    std::size_t delivered = 0;
    std::vector<std::uint64_t> dropped;
    for (const auto& sub : matched)
    {
        if (sub.callback && co_await sub.callback(message))
            ++delivered;
        else
            dropped.push_back(sub.id);
    }
    for (const auto id : dropped)
        unsubscribe(id);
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

auto realtime_hub::subscriber_count(std::string_view tenant_id) const -> std::size_t
{
    std::shared_lock lock{mutex_};
    return static_cast<std::size_t>(std::ranges::count_if(subscribers_,
        [tenant_id](const subscriber_entry& entry) noexcept
        {
            return entry.tenant_id == tenant_id;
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
