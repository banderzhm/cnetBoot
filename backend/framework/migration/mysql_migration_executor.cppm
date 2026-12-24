/**
 * @brief MySQL-backed schema migration executor using session-scoped GET_LOCK
 *        and the schema_migrations history table.
 */
export module cnetboot.framework.migration.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.migration;

export namespace cnetboot::framework::migration {

class mysql_migration_executor final : public migration_executor
{
public:
    explicit mysql_migration_executor(cnetmod::application::mysql_service& mysql) noexcept;

    [[nodiscard]] auto acquire_lock(
        std::string_view lock_name, std::int64_t timeout_seconds)
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto release_lock(std::string_view lock_name)
        -> cnetmod::task<void> override;

    [[nodiscard]] auto ensure_history_table()
        -> cnetmod::task<std::expected<void, std::string>> override;

    [[nodiscard]] auto load_applied()
        -> cnetmod::task<std::expected<std::vector<applied_migration>, std::string>> override;

    [[nodiscard]] auto apply_script(
        const migration_script& script,
        std::span<const std::string> statements)
        -> cnetmod::task<std::expected<void, std::string>> override;

private:
    cnetmod::application::mysql_service* mysql_;
    std::optional<cnetmod::mysql::pooled_connection> lock_conn_;
};

} // namespace cnetboot::framework::migration
