module cnetboot.framework.migration;

import std;
import cnetmod.coro.task;

namespace cnetboot::framework::migration {
namespace {

[[nodiscard]] auto trim(std::string_view text) -> std::string_view
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1U);
}

[[nodiscard]] auto normalize_line_endings(std::string_view input) -> std::string
{
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i)
    {
        if (input[i] == '\r' && i + 1U < input.size() && input[i + 1U] == '\n')
            continue;
        out.push_back(input[i]);
    }
    return out;
}

[[nodiscard]] auto parse_migration_filename(std::string_view filename)
    -> std::expected<std::pair<std::int64_t, std::string>, std::string>
{
    if (!filename.ends_with(".sql") || filename.size() < 7U || filename[0] != 'V')
        return std::unexpected{std::format("invalid migration filename: {}", filename)};
    const auto sep = filename.find("__");
    if (sep == std::string_view::npos || sep <= 1U)
        return std::unexpected{std::format("migration filename missing '__': {}", filename)};
    const auto ver_text = filename.substr(1U, sep - 1U);
    std::int64_t version{};
    const auto [ptr, ec] = std::from_chars(ver_text.data(), ver_text.data() + ver_text.size(), version);
    if (ec != std::errc{} || ptr != ver_text.data() + ver_text.size() || version <= 0)
        return std::unexpected{std::format("invalid migration version in: {}", filename)};
    const auto desc = filename.substr(sep + 2U, filename.size() - (sep + 2U) - 4U);
    if (desc.empty())
        return std::unexpected{std::format("empty migration description in: {}", filename)};
    return std::pair{version, std::string{desc}};
}

} // namespace

auto validate_migration_options(const migration_options& options) -> std::expected<void, std::string>
{
    if (options.directory.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected{"migration.directory must not be empty"};
    if (options.lock_name.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected{"migration.lock_name must not be empty"};
    if (options.lock_timeout_seconds <= 0 || options.lock_timeout_seconds > 600)
        return std::unexpected{"migration.lock_timeout_seconds must be within [1, 600]"};
    return {};
}

auto compute_checksum(std::string_view sql) -> std::string
{
    const auto normalized = normalize_line_endings(sql);
    std::uint64_t h1 = 14695981039346656037ULL;
    std::uint64_t h2 = 1099511628211ULL ^ 0x9e3779b97f4a7c15ULL;
    for (const unsigned char ch : normalized)
    {
        h1 ^= ch;
        h1 *= 1099511628211ULL;
        h2 ^= static_cast<std::uint64_t>(ch) + 0x9e3779b97f4a7c15ULL + (h2 << 6U) + (h2 >> 2U);
    }
    return std::format("{:016x}{:016x}", h1, h2);
}

auto split_sql_statements(std::string_view sql) -> std::vector<std::string>
{
    std::vector<std::string> statements;
    std::string current;
    bool in_single = false;
    bool in_double = false;
    bool in_line_comment = false;
    bool in_block_comment = false;

    for (std::size_t i = 0; i < sql.size(); ++i)
    {
        const char ch = sql[i];
        const char next = (i + 1U < sql.size()) ? sql[i + 1U] : '\0';

        if (in_line_comment)
        {
            if (ch == '\n')
                in_line_comment = false;
            continue;
        }
        if (in_block_comment)
        {
            if (ch == '*' && next == '/')
            {
                in_block_comment = false;
                ++i;
            }
            continue;
        }
        if (!in_single && !in_double)
        {
            if (ch == '-' && next == '-')
            {
                in_line_comment = true;
                ++i;
                continue;
            }
            if (ch == '/' && next == '*')
            {
                in_block_comment = true;
                ++i;
                continue;
            }
            if (ch == ';')
            {
                const auto trimmed = trim(current);
                if (!trimmed.empty())
                    statements.emplace_back(trimmed);
                current.clear();
                continue;
            }
        }
        if (ch == '\'' && !in_double)
        {
            if (in_single && next == '\'')
            {
                current.push_back(ch);
                current.push_back(next);
                ++i;
                continue;
            }
            in_single = !in_single;
        }
        else if (ch == '"' && !in_single)
        {
            in_double = !in_double;
        }
        current.push_back(ch);
    }
    const auto tail = trim(current);
    if (!tail.empty())
        statements.emplace_back(tail);
    return statements;
}

auto load_migration_scripts(const std::filesystem::path& directory)
    -> std::expected<std::vector<migration_script>, std::string>
{
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec) || !std::filesystem::is_directory(directory, ec))
        return std::unexpected{std::format("migration directory not found: {}", directory.string())};

    std::vector<migration_script> scripts;
    for (const auto& entry : std::filesystem::directory_iterator{directory, ec})
    {
        if (ec)
            return std::unexpected{std::format("failed to scan migrations: {}", ec.message())};
        if (!entry.is_regular_file() || entry.path().extension() != ".sql")
            continue;
        const auto filename = entry.path().filename().string();
        auto parsed = parse_migration_filename(filename);
        if (!parsed)
            return std::unexpected{parsed.error()};

        std::ifstream input{entry.path(), std::ios::binary};
        if (!input)
            return std::unexpected{std::format("failed to read migration file: {}", filename)};
        std::string sql{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
        auto checksum = compute_checksum(sql);
        scripts.push_back(
            migration_script{
                .version = parsed->first,
                .description = std::move(parsed->second),
                .filename = filename,
                .sql = std::move(sql),
                .checksum = std::move(checksum),
            });
    }

    std::ranges::sort(scripts, {}, &migration_script::version);
    for (std::size_t i = 1; i < scripts.size(); ++i)
    {
        if (scripts[i].version == scripts[i - 1U].version)
            return std::unexpected{std::format(
                "duplicate migration version V{}: '{}' and '{}'",
                scripts[i].version,
                scripts[i - 1U].filename,
                scripts[i].filename)};
    }
    return scripts;
}

schema_migrator::schema_migrator(migration_executor& executor, migration_options options) noexcept
    : executor_{&executor},
      options_{std::move(options)}
{}

auto schema_migrator::migrate() -> cnetmod::task<std::expected<migration_summary, std::string>>
{
    if (!options_.enabled)
        co_return migration_summary{};
    auto scripts = load_migration_scripts(options_.directory);
    if (!scripts)
        co_return std::unexpected{scripts.error()};
    co_return co_await migrate_scripts(*scripts);
}

auto schema_migrator::migrate_scripts(std::span<const migration_script> scripts)
    -> cnetmod::task<std::expected<migration_summary, std::string>>
{
    if (!options_.enabled)
        co_return migration_summary{};

    const auto locked = co_await executor_->acquire_lock(options_.lock_name, options_.lock_timeout_seconds);
    if (!locked)
        co_return std::unexpected{locked.error()};

    auto finish = [&]() -> cnetmod::task<void> {
        co_await executor_->release_lock(options_.lock_name);
    };

    const auto ensured = co_await executor_->ensure_history_table();
    if (!ensured)
    {
        co_await finish();
        co_return std::unexpected{ensured.error()};
    }

    const auto applied_res = co_await executor_->load_applied();
    if (!applied_res)
    {
        co_await finish();
        co_return std::unexpected{applied_res.error()};
    }

    std::map<std::int64_t, applied_migration> applied_map;
    migration_summary summary{};
    for (const auto& item : *applied_res)
    {
        applied_map.emplace(item.version, item);
        summary.current_version = std::max(summary.current_version, item.version);
    }

    for (const auto& script : scripts)
    {
        if (const auto it = applied_map.find(script.version); it != applied_map.end())
        {
            if (it->second.checksum != script.checksum)
            {
                co_await finish();
                co_return std::unexpected{std::format(
                    "checksum mismatch for applied migration V{} ({}): expected {}, found {}",
                    script.version,
                    script.filename,
                    it->second.checksum,
                    script.checksum)};
            }
            ++summary.already_applied;
            continue;
        }

        if (options_.verify_only)
        {
            ++summary.pending;
            continue;
        }

        const auto statements = split_sql_statements(script.sql);
        const auto applied = co_await executor_->apply_script(script, statements);
        if (!applied)
        {
            co_await finish();
            co_return std::unexpected{std::format(
                "failed to apply migration V{} ({}): {}",
                script.version,
                script.filename,
                applied.error())};
        }
        ++summary.newly_applied;
        summary.current_version = std::max(summary.current_version, script.version);
    }

    co_await finish();
    co_return summary;
}

} // namespace cnetboot::framework::migration
