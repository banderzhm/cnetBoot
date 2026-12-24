module cnetboot.framework.migration.mysql;

import std;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.migration;

namespace cnetboot::framework::migration {

mysql_migration_executor::mysql_migration_executor(
    cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{
}

auto mysql_migration_executor::acquire_lock(
    std::string_view lock_name, std::int64_t timeout_seconds)
    -> cnetmod::task<std::expected<void, std::string>>
{
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{std::format(
            "failed to acquire mysql connection for migration lock: {}",
            conn.error().message())};

    const auto res = co_await (*conn)->execute(cnetmod::mysql::with_params(
        "SELECT GET_LOCK({}, {})",
        {cnetmod::mysql::param_value::from_string(std::string{lock_name}),
         cnetmod::mysql::param_value::from_int(timeout_seconds)}));
    if (!res.ok())
        co_return std::unexpected{std::format("GET_LOCK failed: {}", res.error_msg)};
    if (res.rows.empty() || res.rows[0].empty() || res.rows[0][0].is_null() ||
        res.rows[0][0].get_int64() != 1)
        co_return std::unexpected{std::format(
            "could not acquire migration lock '{}' within {}s",
            lock_name, timeout_seconds)};

    lock_conn_.emplace(std::move(*conn));
    co_return {};
}

auto mysql_migration_executor::release_lock(std::string_view lock_name)
    -> cnetmod::task<void>
{
    if (lock_conn_)
    {
        (void)co_await (*lock_conn_)->execute(cnetmod::mysql::with_params(
            "SELECT RELEASE_LOCK({})",
            {cnetmod::mysql::param_value::from_string(std::string{lock_name})}));
        lock_conn_.reset();
    }
    co_return;
}

auto mysql_migration_executor::ensure_history_table()
    -> cnetmod::task<std::expected<void, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    constexpr std::string_view ddl =
        "CREATE TABLE IF NOT EXISTS schema_migrations ("
        "version BIGINT NOT NULL PRIMARY KEY, "
        "description VARCHAR(255) NOT NULL, "
        "checksum VARCHAR(64) NOT NULL, "
        "applied_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";
    const auto res = co_await (*lock_conn_)->execute(ddl);
    if (!res.ok())
        co_return std::unexpected{std::format(
            "failed to create schema_migrations table: {}", res.error_msg)};
    co_return {};
}

auto mysql_migration_executor::load_applied()
    -> cnetmod::task<std::expected<std::vector<applied_migration>, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    const auto res = co_await (*lock_conn_)->execute(
        "SELECT version, description, checksum FROM schema_migrations ORDER BY version ASC");
    if (!res.ok())
        co_return std::unexpected{std::format(
            "failed to query schema_migrations: {}", res.error_msg)};

    std::vector<applied_migration> out;
    out.reserve(res.rows.size());
    for (const auto& r : res.rows)
    {
        if (r.size() < 3U)
            continue;
        out.push_back(applied_migration{
            .version = r[0].get_int64(),
            .description = std::string{r[1].get_string()},
            .checksum = std::string{r[2].get_string()},
        });
    }
    co_return out;
}

auto mysql_migration_executor::apply_script(
    const migration_script& script,
    std::span<const std::string> statements)
    -> cnetmod::task<std::expected<void, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    for (const auto& stmt : statements)
    {
        const auto exec = co_await (*lock_conn_)->execute(stmt);
        if (!exec.ok())
            co_return std::unexpected{std::format(
                "statement failed in V{}: {}", script.version, exec.error_msg)};
    }

    const auto recorded = co_await (*lock_conn_)->execute(cnetmod::mysql::with_params(
        "INSERT INTO schema_migrations (version, description, checksum) VALUES ({}, {}, {})",
        {cnetmod::mysql::param_value::from_int(script.version),
         cnetmod::mysql::param_value::from_string(script.description),
         cnetmod::mysql::param_value::from_string(script.checksum)}));
    if (!recorded.ok())
        co_return std::unexpected{std::format(
            "failed to record migration V{}: {}", script.version, recorded.error_msg)};
    co_return {};
}

} // namespace cnetboot::framework::migration
