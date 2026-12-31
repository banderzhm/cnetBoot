module;

#include <cnetmod/orm.hpp>

module cnetboot.framework.migration.mysql;

import std;
import cnetboot.framework.db.mysql_statements;
import cnetmod.orm;
import cnetmod.application;
import cnetmod.coro.task;
import cnetmod.protocol.mysql;
import cnetboot.framework.migration;

namespace cnetboot::framework::migration {
struct migration_lock_row
{
    std::int64_t acquired{};
};

struct migration_history_row
{
    std::int64_t version{};
    std::string description;
    std::string checksum;
};

} // namespace cnetboot::framework::migration

CNETMOD_PROJECTION(
    cnetboot::framework::migration::migration_lock_row,
    CNETMOD_FIELD(acquired, "acquired", bigint))

CNETMOD_PROJECTION(
    cnetboot::framework::migration::migration_history_row,
    CNETMOD_FIELD(version, "version", bigint),
    CNETMOD_FIELD(description, "description", varchar),
    CNETMOD_FIELD(checksum, "checksum", varchar))

namespace {
auto migration_sql() -> const cnetboot::framework::db::mysql_statements&
{
    static const cnetboot::framework::db::mysql_statements mapper{
#include "MigrationMapper.xml.inc"
    };
    return mapper;
}
} // namespace

namespace cnetboot::framework::migration {

mysql_migration_executor::mysql_migration_executor(cnetmod::application::mysql_service& mysql) noexcept
    : mysql_{&mysql}
{}

auto mysql_migration_executor::acquire_lock(std::string_view lock_name, std::int64_t timeout_seconds)
    -> cnetmod::task<std::expected<void, std::string>>
{
    if (lock_conn_)
        co_return std::unexpected{"migration lock is already held"};
    auto conn = co_await mysql_->acquire();
    if (!conn)
        co_return std::unexpected{
            std::format("failed to acquire mysql connection for migration lock: {}", conn.error().message())
        };

    cnetmod::orm::param_context acquire_args;
    acquire_args.set("lockName", std::string{lock_name});
    acquire_args.set("timeoutSeconds", timeout_seconds);
    const auto res = co_await migration_sql().select<migration_lock_row>(
        conn->get(),
        "MigrationMapper.acquire",
        std::move(acquire_args));
    if (!res)
    {
        (*conn)->close();
        co_return std::unexpected{std::format("GET_LOCK failed: {}", res.error())};
    }
    if (res->size() != 1 || res->front().acquired != 1)
        co_return std::unexpected{
            std::format("could not acquire migration lock '{}' within {}s", lock_name, timeout_seconds)
        };

    lock_conn_.emplace(std::move(*conn));
    co_return {};
}

auto mysql_migration_executor::release_lock(std::string_view lock_name) -> cnetmod::task<void>
{
    if (lock_conn_)
    {
        cnetmod::orm::param_context release_args;
        release_args.set("lockName", std::string{lock_name});
        const auto released = co_await migration_sql().select<migration_lock_row>(
            lock_conn_->get(),
            "MigrationMapper.release",
            std::move(release_args));
        if (!released || released->size() != 1 || released->front().acquired != 1)
            (*lock_conn_)->close();
        lock_conn_.reset();
    }
    co_return;
}

auto mysql_migration_executor::ensure_history_table() -> cnetmod::task<std::expected<void, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    constexpr std::string_view ddl =
#include "schema_history.sql.inc"
        ;
    cnetmod::orm::mysql_database_session session{lock_conn_->get()};
    const auto res = co_await session.execute(ddl);
    if (!res.ok())
        co_return std::unexpected{
            std::format("failed to create schema_migrations table: {}", res.error_msg)
        };
    co_return {};
}

auto mysql_migration_executor::load_applied()
    -> cnetmod::task<std::expected<std::vector<applied_migration>, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    auto res = co_await migration_sql().select<migration_history_row>(
        lock_conn_->get(),
        "MigrationMapper.history");
    if (!res)
        co_return std::unexpected{std::format("failed to query schema_migrations: {}", res.error())};
    std::vector<applied_migration> out;
    out.reserve(res->size());
    for (auto& row : *res)
        out.push_back(
            applied_migration{
                .version = row.version,
                .description = std::move(row.description),
                .checksum = std::move(row.checksum)
            });
    co_return out;
}

auto mysql_migration_executor::apply_script(
    const migration_script& script,
    std::span<const std::string> statements) -> cnetmod::task<std::expected<void, std::string>>
{
    if (!lock_conn_)
        co_return std::unexpected{"migration lock connection is not active"};

    cnetmod::orm::mysql_database_session session{lock_conn_->get()};
    for (const auto& stmt : statements)
    {
        const auto exec = co_await session.execute(stmt);
        if (!exec.ok())
            co_return std::unexpected{
                std::format("statement failed in V{}: {}", script.version, exec.error_msg)
            };
    }

    cnetmod::orm::param_context record_args;
    record_args.set("version", script.version);
    record_args.set("description", script.description);
    record_args.set("checksum", script.checksum);
    const auto recorded = co_await migration_sql().execute(
        lock_conn_->get(),
        "MigrationMapper.record",
        std::move(record_args));
    if (!recorded.ok())
        co_return std::unexpected{
            std::format("failed to record migration V{}: {}", script.version, recorded.error_msg)
        };
    co_return {};
}

} // namespace cnetboot::framework::migration
