/**
 * @brief Transactional outbox pattern with exponential backoff retries,
 *        dead-letter queue (DLQ), and administrative replay.
 */
export module cnetboot.framework.outbox;

import std;
import cnetmod.coro.mutex;
import cnetmod.coro.task;

export namespace cnetboot::framework::outbox {

enum class outbox_status
{
    pending,
    processing,
    dispatched,
    dead_letter,
};

struct outbox_event
{
    std::int64_t id{};
    std::string tenant_id{"default"};
    std::string aggregate_type;
    std::string aggregate_id;
    std::string event_type;
    std::string payload_json;
    std::string event_key;
    std::int64_t lease_version{};
    outbox_status status{outbox_status::pending};
    int retry_count{0};
    int max_retries{5};
    std::int64_t next_attempt_at_ms{0};
    std::string last_error;
};

struct outbox_relay_options
{
    std::size_t batch_size{64};
    std::chrono::milliseconds lease_ttl{30000};
    std::int64_t base_backoff_ms{1000};
    std::int64_t max_backoff_ms{60000};
};

struct outbox_relay_report
{
    std::size_t fetched{};
    std::size_t dispatched{};
    std::size_t retried{};
    std::size_t dead_lettered{};
};

struct outbox_backlog
{
    std::int64_t pending{}, processing{}, dead_letters{}, overdue_ms{};
};

class outbox_store
{
public:
    virtual ~outbox_store() = default;

    [[nodiscard]] virtual auto backlog(std::int64_t now_ms)
        -> cnetmod::task<std::expected<outbox_backlog, std::string>> = 0;

    [[nodiscard]] virtual auto append(outbox_event event)
        -> cnetmod::task<std::expected<std::int64_t, std::string>> = 0;

    [[nodiscard]] virtual auto fetch_due(std::int64_t now_ms, std::size_t limit)
        -> cnetmod::task<std::expected<std::vector<outbox_event>, std::string>> = 0;

    [[nodiscard]] virtual auto claim(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto renew(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto mark_dispatched(const outbox_event& claim)
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto mark_retry(
        const outbox_event& claim,
        int retry_count,
        std::int64_t next_attempt_at_ms,
        std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto mark_dead_letter(
        const outbox_event& claim,
        int retry_count,
        std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto replay_dead_letter(std::int64_t id, std::int64_t now_ms)
        -> cnetmod::task<std::expected<bool, std::string>> = 0;

    [[nodiscard]] virtual auto count_by_status(outbox_status status)
        -> cnetmod::task<std::expected<std::size_t, std::string>> = 0;
};

class in_memory_outbox_store final : public outbox_store
{
public:
    [[nodiscard]] auto backlog(std::int64_t now_ms)
        -> cnetmod::task<std::expected<outbox_backlog, std::string>> override;

    [[nodiscard]] auto append(outbox_event event)
        -> cnetmod::task<std::expected<std::int64_t, std::string>> override;

    [[nodiscard]] auto fetch_due(std::int64_t now_ms, std::size_t limit)
        -> cnetmod::task<std::expected<std::vector<outbox_event>, std::string>> override;

    [[nodiscard]] auto claim(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto renew(const outbox_event& event, std::int64_t now_ms, std::int64_t until_ms)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto mark_dispatched(const outbox_event& claim)
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto mark_retry(
        const outbox_event& claim,
        int retry_count,
        std::int64_t next_attempt_at_ms,
        std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto mark_dead_letter(
        const outbox_event& claim,
        int retry_count,
        std::string_view error_message) -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto replay_dead_letter(std::int64_t id, std::int64_t now_ms)
        -> cnetmod::task<std::expected<bool, std::string>> override;

    [[nodiscard]] auto count_by_status(outbox_status status)
        -> cnetmod::task<std::expected<std::size_t, std::string>> override;

    [[nodiscard]] auto find(std::int64_t id) -> cnetmod::task<std::optional<outbox_event>>;

private:
    cnetmod::async_mutex mutex_;
    std::int64_t next_id_{1};
    std::map<std::int64_t, outbox_event> events_;
};

using outbox_handler_fn =
    std::function<cnetmod::task<std::expected<void, std::string>>(const outbox_event&)>;

class outbox_relay
{
public:
    outbox_relay(std::shared_ptr<outbox_store> store, outbox_relay_options options = {}) noexcept;

    void register_handler(std::string event_type, outbox_handler_fn handler);

    [[nodiscard]] auto poll_once(std::int64_t now_ms, std::stop_token stop = {})
        -> cnetmod::task<std::expected<outbox_relay_report, std::string>>;

private:
    std::shared_ptr<outbox_store> store_;
    outbox_relay_options options_;
    std::unordered_map<std::string, outbox_handler_fn> handlers_;
};

} // namespace cnetboot::framework::outbox
