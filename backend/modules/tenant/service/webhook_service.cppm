export module cnetboot.tenant.service.webhook_service;

import std;
import cnetmod.coro.shared_mutex;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

export namespace cnetboot::tenant {

using cnetboot::framework::saas::tenant_scope;
using cnetboot::framework::saas::tenant_capsule_store;
using cnetboot::framework::saas::event_reactor;

struct webhook_subscription
{
    std::string subscription_id;
    std::string tenant_id;
    std::string endpoint_url;
    std::string signing_secret;
    std::set<std::string, std::less<>> events;
    bool enabled{true};
};

struct webhook_delivery
{
    std::string delivery_id;
    std::string subscription_id;
    std::string tenant_id;
    std::string endpoint_url;
    std::string event_type;
    std::string payload;
    std::int64_t timestamp_sec{};
    std::string signature; ///< "v1=<hex-hmac-sha256>"
};

using webhook_transport = std::function<cnetmod::task<bool>(const webhook_delivery&)>;

[[nodiscard]] auto sign_webhook_payload(
    std::string_view secret,
    std::int64_t timestamp_sec,
    std::string_view payload) -> std::string;

[[nodiscard]] auto verify_webhook_signature(
    std::string_view secret,
    std::int64_t timestamp_sec,
    std::string_view payload,
    std::string_view signature) noexcept -> bool;

struct webhook_dispatch_result
{
    std::size_t matched{};
    std::size_t delivered{};

    [[nodiscard]] auto complete() const noexcept -> bool
    {
        return matched == delivered;
    }
};

class webhook_dispatcher
{
public:
    explicit webhook_dispatcher(webhook_transport transport) noexcept;

    auto register_subscription(const tenant_scope& scope, webhook_subscription subscription)
        -> cnetmod::task<void>;

    auto hydrate(webhook_subscription subscription) -> cnetmod::task<void>;
    auto update_subscription(webhook_subscription settings) -> cnetmod::task<void>;
    auto remove_subscription(std::string_view tenant_id, std::string_view id) -> cnetmod::task<void>;

    [[nodiscard]] auto dispatch_report(
        const tenant_scope& scope,
        std::string_view event_type,
        std::string payload,
        std::int64_t outbox_id = 0) -> cnetmod::task<webhook_dispatch_result>;

    [[nodiscard]] auto dispatch(const tenant_scope& scope, std::string_view event_type, std::string payload)
        -> cnetmod::task<std::size_t>;

private:
    mutable cnetmod::async_shared_mutex state_guard_;
    std::vector<webhook_subscription> subscriptions_;
    std::atomic<std::uint64_t> sequence_{0};
    webhook_transport transport_;
};

[[nodiscard]] auto make_webhook_reactor(
    webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules,
    std::string topic_pattern = "*") -> event_reactor;

} // namespace cnetboot::tenant
