
export module cnetboot.framework.saas.event_spine;

import std;
import cnetmod.coro.task;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.api_key_webhook;

export namespace cnetboot::framework::saas {


struct tenant_event
{
    std::string event_id;
    std::string tenant_id;
    std::string event_type;     ///< e.g. "order.created", "user.invited"
    std::string aggregate_type; ///< e.g. "order", "user"
    std::string aggregate_id;
    std::string actor_id;
    std::string payload_json;
    std::string before_json;    ///< Optional pre-change snapshot for audit diff.
    std::string after_json;     ///< Optional post-change snapshot for audit diff.
    std::int64_t occurred_at_ms{};
};


using reactor_handler = std::function<cnetmod::task<bool>(const tenant_event&)>;


struct event_reactor
{
    std::string name;
    std::string topic_pattern{"*"}; ///< "*", "order.*", or exact match.
    reactor_handler handler;
};


struct fanout_report
{
    std::size_t matched_reactors{};
    std::size_t succeeded{};
    std::vector<std::string> failed_reactors;
};


/**
 * @brief Unified tenant-scoped event spine fanning out one business event to
 *        independent reactors (audit diff, signed webhooks, notifications, realtime push).
 */
class event_spine
{
public:
    void add_reactor(event_reactor reactor);

    [[nodiscard]] auto publish(const tenant_scope& scope, tenant_event event)
        -> cnetmod::task<fanout_report>;

private:
    mutable std::shared_mutex mutex_;
    std::vector<event_reactor> reactors_;
    std::atomic<std::uint64_t> sequence_{0};
};


[[nodiscard]] auto make_webhook_reactor(webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules, std::string topic_pattern = "*")
    -> event_reactor;

} // namespace cnetboot::framework::saas
