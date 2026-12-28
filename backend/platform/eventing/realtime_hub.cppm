
export module cnetboot.framework.saas.realtime_hub;

import std;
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
public:
    class subscription_handle
    {
    public:
        subscription_handle() noexcept = default;
        subscription_handle(realtime_hub* hub, std::uint64_t id) noexcept;
        subscription_handle(const subscription_handle&) = delete;
        auto operator=(const subscription_handle&) -> subscription_handle& = delete;
        subscription_handle(subscription_handle&& other) noexcept;
        auto operator=(subscription_handle&& other) noexcept -> subscription_handle&;
        ~subscription_handle();

    private:
        realtime_hub* hub_{nullptr};
        std::uint64_t id_{0};
    };

    explicit realtime_hub(cluster_broadcast_fn cluster_broadcast = {}) noexcept;

    [[nodiscard]] auto subscribe(const tenant_scope& scope, std::string channel,
        realtime_subscriber_fn callback) -> subscription_handle;

    [[nodiscard]] auto publish_local(const tenant_scope& scope, std::string channel,
        std::string event_type, std::string payload_json) -> cnetmod::task<std::size_t>;

    /// Delivers a message received from another instance (no re-broadcast).
    [[nodiscard]] auto ingest_remote(const realtime_message& message)
        -> cnetmod::task<std::size_t>;

    [[nodiscard]] auto subscriber_count(std::string_view tenant_id) const -> std::size_t;

private:
    struct subscriber_entry
    {
        std::uint64_t id{};
        std::string tenant_id;
        std::string channel;
        realtime_subscriber_fn callback;
    };

    void unsubscribe(std::uint64_t id) noexcept;
    [[nodiscard]] auto deliver_local(const realtime_message& message)
        -> cnetmod::task<std::size_t>;

    mutable std::shared_mutex mutex_;
    std::vector<subscriber_entry> subscribers_;
    std::atomic<std::uint64_t> next_sub_id_{0};
    std::atomic<std::uint64_t> next_seq_{0};
    cluster_broadcast_fn cluster_broadcast_;
};


[[nodiscard]] auto make_realtime_reactor(realtime_hub& hub,
    std::string channel = "events", std::string topic_pattern = "*") -> event_reactor;

} // namespace cnetboot::framework::saas
