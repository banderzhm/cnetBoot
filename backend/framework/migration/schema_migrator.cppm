module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Versioned SQL schema migration engine with checksum verification and
 *        distributed advisory locking.
 */
export module cnetboot.framework.migration;

import std;
import cnetmod.coro.task;
import cnetmod.json;

export namespace cnetboot::framework::migration {

struct migration_script
{
    std::int64_t version{};
    std::string description;
    std::string filename;
    std::string sql;
    std::string checksum;
};

struct applied_migration
{
    std::int64_t version{};
    std::string description;
    std::string checksum;
};

struct migration_options
{
    bool enabled{true};
    bool verify_only{false};
    std::string directory{"migrations"};
    std::string lock_name{"cnetboot_schema_migration"};
    std::int64_t lock_timeout_seconds{30};
};

struct migration_summary
{
    std::int64_t current_version{};
    std::size_t already_applied{};
    std::size_t newly_applied{};
    std::size_t pending{};
};

class migration_executor
{
public:
    virtual ~migration_executor() = default;

    [[nodiscard]] virtual auto acquire_lock(
        std::string_view lock_name, std::int64_t timeout_seconds)
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto release_lock(std::string_view lock_name)
        -> cnetmod::task<void> = 0;

    [[nodiscard]] virtual auto ensure_history_table()
        -> cnetmod::task<std::expected<void, std::string>> = 0;

    [[nodiscard]] virtual auto load_applied()
        -> cnetmod::task<std::expected<std::vector<applied_migration>, std::string>> = 0;

    [[nodiscard]] virtual auto apply_script(
        const migration_script& script,
        std::span<const std::string> statements)
        -> cnetmod::task<std::expected<void, std::string>> = 0;
};

[[nodiscard]] auto validate_migration_options(const migration_options& options)
    -> std::expected<void, std::string>;

[[nodiscard]] auto compute_checksum(std::string_view sql) -> std::string;

[[nodiscard]] auto split_sql_statements(std::string_view sql)
    -> std::vector<std::string>;

[[nodiscard]] auto load_migration_scripts(const std::filesystem::path& directory)
    -> std::expected<std::vector<migration_script>, std::string>;

class schema_migrator
{
public:
    schema_migrator(migration_executor& executor, migration_options options) noexcept;

    [[nodiscard]] auto migrate()
        -> cnetmod::task<std::expected<migration_summary, std::string>>;

    [[nodiscard]] auto migrate_scripts(std::span<const migration_script> scripts)
        -> cnetmod::task<std::expected<migration_summary, std::string>>;

private:
    migration_executor* executor_;
    migration_options options_;
};

} // namespace cnetboot::framework::migration

CNETMOD_JSON(cnetboot::framework::migration::migration_options,
    CNETMOD_JSON_FIELD(enabled),
    CNETMOD_JSON_FIELD(verify_only),
    CNETMOD_JSON_FIELD(directory),
    CNETMOD_JSON_FIELD(lock_name),
    CNETMOD_JSON_FIELD(lock_timeout_seconds))
