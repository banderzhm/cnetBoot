import std;
import cnetmod.coro.task;
import cnetboot.framework.migration;

namespace {

namespace mig = cnetboot::framework::migration;

class mock_executor final : public mig::migration_executor
{
public:
    bool lock_held{false};
    bool history_ensured{false};
    std::vector<mig::applied_migration> applied;
    std::vector<std::string> executed_statements;

    auto acquire_lock(std::string_view, std::int64_t)
        -> cnetmod::task<std::expected<void, std::string>> override
    {
        if (lock_held)
            co_return std::unexpected{"lock already held"};
        lock_held = true;
        co_return {};
    }

    auto release_lock(std::string_view) -> cnetmod::task<void> override
    {
        lock_held = false;
        co_return;
    }

    auto ensure_history_table() -> cnetmod::task<std::expected<void, std::string>> override
    {
        history_ensured = true;
        co_return {};
    }

    auto load_applied()
        -> cnetmod::task<std::expected<std::vector<mig::applied_migration>, std::string>> override
    {
        co_return applied;
    }

    auto apply_script(const mig::migration_script& script, std::span<const std::string> statements)
        -> cnetmod::task<std::expected<void, std::string>> override
    {
        for (const auto& stmt : statements)
            executed_statements.push_back(stmt);
        applied.push_back(
            mig::applied_migration{
                .version = script.version,
                .description = script.description,
                .checksum = script.checksum,
            });
        co_return {};
    }
};

} // namespace

auto main() -> int
{
    int failures = 0;
    const auto check = [&failures](bool condition, std::string_view what) {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << what << '\n';
        }
    };

    check(
        mig::compute_checksum("SELECT 1;\r\n") == mig::compute_checksum("SELECT 1;\n"),
        "checksum normalizes CRLF to LF");

    const auto stmts = mig::split_sql_statements(
        "-- leading comment\n"
        "CREATE TABLE t (a VARCHAR(16) DEFAULT 'x;y');\n"
        "/* block; comment */\n"
        "INSERT INTO t VALUES ('ok');");
    check(stmts.size() == 2U, "statement splitter respects comments and quoted semicolons");

    const std::vector<mig::migration_script> scripts{
        {.version = 1,
            .description = "init",
            .filename = "V001__init.sql",
            .sql = "CREATE TABLE a (id INT); CREATE TABLE b (id INT);",
            .checksum = mig::compute_checksum("CREATE TABLE a (id INT); CREATE TABLE b (id INT);")},
        {.version = 2,
            .description = "idx",
            .filename = "V002__idx.sql",
            .sql = "CREATE INDEX idx_a ON a(id);",
            .checksum = mig::compute_checksum("CREATE INDEX idx_a ON a(id);")},
    };

    mock_executor exec;
    mig::schema_migrator migrator{exec, {.enabled = true, .verify_only = false}};

    const auto first = cnetmod::sync_wait(migrator.migrate_scripts(scripts));
    check(first.has_value(), "first migration run succeeds");
    if (first)
    {
        check(first->newly_applied == 2U, "two scripts applied");
        check(first->already_applied == 0U, "zero previously applied");
        check(first->current_version == 2, "current version is 2");
    }
    check(!exec.lock_held, "migration lock released after completion");
    check(exec.executed_statements.size() == 3U, "all three SQL statements executed");

    const auto second = cnetmod::sync_wait(migrator.migrate_scripts(scripts));
    check(
        second.has_value() && second->newly_applied == 0U && second->already_applied == 2U,
        "re-running migrations is idempotent");

    auto tampered = scripts;
    tampered[0].checksum = "deadbeef";
    const auto mismatch = cnetmod::sync_wait(migrator.migrate_scripts(tampered));
    check(!mismatch.has_value(), "tampered checksum is rejected");
    check(!exec.lock_held, "lock released even after checksum failure");

    return failures == 0 ? 0 : 1;
}
