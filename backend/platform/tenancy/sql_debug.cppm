/**
 * @brief Console SQL debug formatter and cnetmod ORM performance logger configurator.
 *
 * Renders parameterized MySQL (`?`) and PostgreSQL (`$1..$N`) statements into
 * copy-pasteable executable SQL for rapid local debugging and reproduction.
 */
export module cnetboot.framework.sql_debug;

import std;
import cnetmod.core.log;
import cnetmod.orm;

export namespace cnetboot::framework {

[[nodiscard]] inline auto format_sql_param(const cnetmod::orm::param_value& p,
    std::size_t max_str_len = 256) -> std::string
{
    using kind_t = cnetmod::orm::param_value::kind_t;
    switch (p.kind)
    {
    case kind_t::null_kind:
        return "NULL";
    case kind_t::int64_kind:
        return std::to_string(p.int_val);
    case kind_t::uint64_kind:
        return std::to_string(p.uint_val);
    case kind_t::double_kind:
        return std::format("{}", p.double_val);
    case kind_t::string_kind:
    {
        const auto len = std::min(p.str_val.size(), max_str_len);
        std::string out;
        out.reserve(len + 8);
        out.push_back('\'');
        for (std::size_t i = 0; i < len; ++i)
        {
            const char ch = p.str_val[i];
            if (ch == '\'')
                out.append("''");
            else
                out.push_back(ch);
        }
        if (p.str_val.size() > max_str_len)
            out.append("...");
        out.push_back('\'');
        return out;
    }
    case kind_t::blob_kind:
        return std::format("'<blob {} bytes>'", p.str_val.size());
    case kind_t::date_kind:
    case kind_t::datetime_kind:
    case kind_t::time_kind:
        return "'<temporal>'";
    }
    return "NULL";
}

/// Renders a parameterized statement into executable SQL for console debug logging
/// across both MySQL (`?`) and PostgreSQL (`$1..$N`) dialects.
[[nodiscard]] inline auto format_executable_sql(
    const cnetmod::orm::intercepted_statement& stmt,
    cnetmod::orm::sql_dialect dialect = cnetmod::orm::sql_dialect::mysql) -> std::string
{
    std::string out;
    out.reserve(stmt.sql.size() + stmt.parameters.size() * 12);

    bool in_single_quote = false;
    std::size_t mysql_idx = 0;
    const auto& sql = stmt.sql;

    for (std::size_t i = 0; i < sql.size(); ++i)
    {
        const char ch = sql[i];
        if (ch == '\'')
        {
            in_single_quote = !in_single_quote;
            out.push_back(ch);
            continue;
        }
        if (in_single_quote)
        {
            out.push_back(ch);
            continue;
        }

        if (dialect == cnetmod::orm::sql_dialect::mysql && ch == '?')
        {
            if (mysql_idx < stmt.parameters.size())
                out.append(format_sql_param(stmt.parameters[mysql_idx++]));
            else
                out.push_back('?');
            continue;
        }

        if (dialect == cnetmod::orm::sql_dialect::postgresql && ch == '$' &&
            i + 1 < sql.size() && std::isdigit(static_cast<unsigned char>(sql[i + 1])))
        {
            std::size_t j = i + 1;
            std::size_t num = 0;
            while (j < sql.size() && std::isdigit(static_cast<unsigned char>(sql[j])))
            {
                num = num * 10 + static_cast<std::size_t>(sql[j] - '0');
                ++j;
            }
            if (num >= 1 && num <= stmt.parameters.size())
            {
                out.append(format_sql_param(stmt.parameters[num - 1]));
                i = j - 1;
                continue;
            }
        }

        out.push_back(ch);
    }
    return out;
}

/// Logs an executable SQL statement to the console via cnetmod logger::debug.
inline void log_sql_debug(std::string_view tag,
    const cnetmod::orm::intercepted_statement& stmt,
    cnetmod::orm::sql_dialect dialect = cnetmod::orm::sql_dialect::mysql,
    std::chrono::microseconds elapsed = {})
{
    if (elapsed.count() > 0)
    {
        logger::debug{"[SQL:{}] ({} us) {}", tag, elapsed.count(),
            format_executable_sql(stmt, dialect)};
    }
    else
    {
        logger::debug{"[SQL:{}] {}", tag, format_executable_sql(stmt, dialect)};
    }
}

/// Configures cnetmod's global ORM performance interceptor for console SQL logging
/// and slow-query alerting.
inline void configure_sql_debug_logging(bool log_all_queries,
    std::int64_t slow_query_threshold_ms = 200)
{
    cnetmod::orm::performance_config cfg{};
    cfg.enabled = true;
    cfg.log_all_queries = log_all_queries;
    cfg.log_slow_queries = true;
    cfg.slow_query_threshold = std::chrono::milliseconds{
        slow_query_threshold_ms > 0 ? slow_query_threshold_ms : 200};
    cnetmod::orm::global_performance_interceptor().set_config(cfg);
}

} // namespace cnetboot::framework
