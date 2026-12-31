
export module cnetboot.tenant.service.api_key_webhook;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.event_spine;

export namespace cnetboot::tenant {

using cnetboot::framework::saas::tenant_scope;
using cnetboot::framework::saas::tenant_capsule_store;
using cnetboot::framework::saas::event_reactor;

struct api_key_record
{
    std::string key_id;
    std::string tenant_id;
    std::string name;
    std::string prefix;
    std::string key_hash;
    std::set<std::string, std::less<>> scopes;
    std::int64_t created_at_ms{};
    std::int64_t expires_at_ms{0}; ///< 0 means no expiration.
    bool revoked{false};

    [[nodiscard]] auto has_scope(std::string_view scope) const noexcept -> bool;
};

struct issued_api_key
{
    api_key_record record;
    std::string plaintext; ///< Returned once on creation; never stored.
};

class api_key_store
{
public:
    [[nodiscard]] static auto prepare_issue(const tenant_scope& scope, std::string name,
        std::vector<std::string> scopes, std::int64_t ttl_ms = 0) -> issued_api_key;

    [[nodiscard]] auto issue(const tenant_scope& scope, std::string name,
        std::vector<std::string> scopes, std::int64_t ttl_ms = 0) -> issued_api_key;

    [[nodiscard]] auto authenticate(std::string_view raw_key,
        std::int64_t now_ms = 0) const
        -> std::expected<api_key_record, cnetboot::framework::error::error_code>;

    auto revoke(const tenant_scope& scope, std::string_view key_id) -> bool;

    void hydrate(api_key_record record);

    [[nodiscard]] auto find_by_id(std::string_view key_id) const
        -> std::optional<api_key_record>;

private:
    mutable std::shared_mutex mutex_;
    std::map<std::string, api_key_record, std::less<>> by_id_;
    std::map<std::string, std::string, std::less<>> hash_to_id_;
};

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

[[nodiscard]] auto sign_webhook_payload(std::string_view secret,
    std::int64_t timestamp_sec, std::string_view payload) -> std::string;

[[nodiscard]] auto verify_webhook_signature(std::string_view secret,
    std::int64_t timestamp_sec, std::string_view payload,
    std::string_view signature) noexcept -> bool;

struct webhook_dispatch_result
{
    std::size_t matched{};
    std::size_t delivered{};

    [[nodiscard]] auto complete() const noexcept -> bool { return matched == delivered; }
};

class webhook_dispatcher
{
public:
    explicit webhook_dispatcher(webhook_transport transport) noexcept;

    void register_subscription(const tenant_scope& scope,
        webhook_subscription subscription);

    void hydrate(webhook_subscription subscription);
    void update_subscription(webhook_subscription settings);
    void remove_subscription(std::string_view tenant_id, std::string_view id);

    [[nodiscard]] auto dispatch_report(const tenant_scope& scope,
        std::string_view event_type, std::string payload, std::int64_t outbox_id = 0)
        -> cnetmod::task<webhook_dispatch_result>;

    [[nodiscard]] auto dispatch(const tenant_scope& scope,
        std::string_view event_type, std::string payload)
        -> cnetmod::task<std::size_t>;

private:
    mutable std::shared_mutex mutex_;
    std::vector<webhook_subscription> subscriptions_;
    std::atomic<std::uint64_t> sequence_{0};
    webhook_transport transport_;
};

[[nodiscard]] auto make_webhook_reactor(webhook_dispatcher& dispatcher,
    const tenant_capsule_store& capsules, std::string topic_pattern = "*")
    -> event_reactor;

} // namespace cnetboot::tenant
