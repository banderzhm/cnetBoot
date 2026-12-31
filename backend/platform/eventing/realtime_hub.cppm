
export module cnetboot.framework.saas.realtime_hub;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

export namespace cnetboot::framework::saas {

struct realtime_message
{
    std::string tenant_id;
    std::string channel; ///< e.g. "notifications", "jobs", "*"
    std::string event_type;
    std::string payload_json;
    std::uint64_t sequence{};
};

using realtime_subscriber_fn = std::function<cnetmod::task<bool>(const realtime_message&)>;
using cluster_broadcast_fn = std::function<cnetmod::task<void>(const realtime_message&)>;

/**
 * @brief Tenant-isolated realtime push hub supporting WebSocket/SSE subscribers
 *        and optional cross-instance cluster broadcast (e.g. Redis Pub/Sub).
 */
class realtime_hub
{
    struct subscriber_entry;

public:
    class subscription_handle
    {
    public:
        subscription_handle() noexcept = default;
        subscription_handle(const subscription_handle&) = delete;
        auto operator=(const subscription_handle&) -> subscription_handle& = delete;
        subscription_handle(subscription_handle&&) noexcept = default;
        auto operator=(subscription_handle&&) noexcept -> subscription_handle& = default;

    private:
        friend class realtime_hub;
        explicit subscription_handle(std::shared_ptr<subscriber_entry> entry) noexcept
            : entry_{std::move(entry)}
        {}
        std::shared_ptr<subscriber_entry> entry_;
    };

    explicit realtime_hub(cluster_broadcast_fn cluster_broadcast = {}) noexcept;

    [[nodiscard]] auto subscribe(
        const tenant_scope& scope,
        std::string channel,
        realtime_subscriber_fn callback) -> cnetmod::task<subscription_handle>;

    [[nodiscard]] auto publish_local(
        const tenant_scope& scope,
        std::string channel,
        std::string event_type,
        std::string payload_json) -> cnetmod::task<std::size_t>;

    /// Delivers a message received from another instance (no re-broadcast).
    [[nodiscard]] auto ingest_remote(const realtime_message& message) -> cnetmod::task<std::size_t>;

    [[nodiscard]] auto subscriber_count(std::string_view tenant_id) const -> cnetmod::task<std::size_t>;

private:
    struct subscriber_entry
    {
        std::atomic_bool active{true};
        std::string tenant_id;
        std::string channel;
        realtime_subscriber_fn callback;
    };

    [[nodiscard]] auto deliver_local(const realtime_message& message) -> cnetmod::task<std::size_t>;

    mutable cnetmod::async_shared_mutex state_;
    // Handles own the callbacks. Destruction never needs to wait for a writer.
    std::vector<std::weak_ptr<subscriber_entry>> subscribers_;
    std::size_t sweep_at_{64};
    std::atomic<std::uint64_t> next_seq_{0};
    cluster_broadcast_fn cluster_broadcast_;
};

[[nodiscard]] auto make_realtime_reactor(
    realtime_hub& hub,
    std::string channel = "events",
    std::string topic_pattern = "*") -> event_reactor;

} // namespace cnetboot::framework::saas
