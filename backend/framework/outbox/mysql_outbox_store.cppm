/**
 * @brief MySQL-backed transactional outbox store persisted in sys_outbox_event.
 */
export module cnetboot.framework.outbox.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.outbox;

export namespace cnetboot::framework::outbox {

class mysql_outbox_store final : public outbox_store
{
public:
    explicit mysql_outbox_store(cnetmod::application::mysql_service& mysql) noexcept;

    /// Append an outbox event on a caller-owned MySQL connection (e.g. inside an active
    /// unit_of_work transaction). Single source of truth for sys_outbox_event SQL.
    [[nodiscard]] auto backlog(std::int64_t now_ms)
        -> cnetmod::task<std::expected<outbox_backlog, std::string>> override;

    [[nodiscard]] static auto append_on(cnetmod::mysql::client& conn, const outbox_event& event)
        -> cnetmod::task<std::expected<std::int64_t, std::string>>;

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

private:
    cnetmod::application::mysql_service* mysql_;
};

} // namespace cnetboot::framework::outbox
