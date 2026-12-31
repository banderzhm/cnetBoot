/**
 * @brief Bridges cnetBoot dual-axis hierarchy_scope directly into cnetmod's
 *        native fail-closed ORM/XML multi_tenant and data_permission interceptors.
 */
export module cnetboot.framework.saas.hierarchy_orm_bridge;

import std;
import cnetmod.orm;
import cnetboot.framework.saas.hierarchy_scope;

export namespace cnetboot::framework::saas {

/// Converts the outer Tenant Pyramid axis into cnetmod::orm::tenant_scope.
[[nodiscard]] inline auto to_orm_tenant_scope(const hierarchy_scope& scope) -> cnetmod::orm::tenant_scope
{
    return cnetmod::orm::tenant_scope{
        .tenant_id = scope.tenant_id(),
        .readable_tenant_ids = {scope.readable_tenant_ids().begin(), scope.readable_tenant_ids().end()},
        .writable_tenant_ids = {scope.writable_tenant_ids().begin(), scope.writable_tenant_ids().end()},
    };
}

/// Converts the inner Department/Owner Pyramid axis into cnetmod::orm::data_permission_scope.
[[nodiscard]] inline auto to_orm_data_permission_scope(const hierarchy_scope& scope)
    -> cnetmod::orm::data_permission_scope
{
    cnetmod::orm::data_permission_scope out{};
    out.owner_id = scope.user_id();

    switch (scope.data_scope())
    {
        case hierarchy_data_scope::all:
            out.unrestricted = true;
            break;
        case hierarchy_data_scope::dept_and_children:
        case hierarchy_data_scope::dept_only:
        case hierarchy_data_scope::custom:
            out.partition_ids.assign(scope.readable_dept_ids().begin(), scope.readable_dept_ids().end());
            out.writable_partition_ids = std::vector<std::int64_t>{
                scope.writable_dept_ids().begin(),
                scope.writable_dept_ids().end()
            };
            break;
        case hierarchy_data_scope::self_only:
            out.include_owner = true;
            break;
    }
    return out;
}

/// Applies both cnetmod fail-closed interceptors (Tenant Pyramid + Department/Owner Pyramid)
/// to any ORM or XML parameterized statement for a CNETMOD_MODEL type.
template <cnetmod::orm::Model T>
[[nodiscard]] auto apply_dual_axis_rls(
    cnetmod::orm::sql_operation operation,
    cnetmod::orm::intercepted_statement statement,
    const hierarchy_scope& scope,
    cnetmod::orm::sql_dialect dialect = cnetmod::orm::sql_dialect::mysql,
    bool enforce_insert = true,
    std::string mapped_table = {}) -> std::expected<cnetmod::orm::intercepted_statement, std::string>
{
    const auto& meta = cnetmod::orm::model_traits<T>::meta();
    const auto table_name = mapped_table.empty() ? meta.table_name : std::string_view{mapped_table};

    // Axis 1: Tenant Pyramid RLS (multi_tenant)
    for (const auto& field : meta.fields)
    {
        if (cnetmod::orm::has_flag(field.col.flags, cnetmod::orm::col_flag::tenant_id))
        {
            auto tenant_checked = cnetmod::orm::apply_tenant_scope(
                operation,
                std::move(statement),
                table_name,
                field.col.column_name,
                to_orm_tenant_scope(scope),
                dialect);
            if (!tenant_checked)
                return std::unexpected{std::move(tenant_checked.error())};
            statement = std::move(*tenant_checked);
            break;
        }
    }

    // Axis 2: Department / Owner Pyramid RLS (data_permission)
    cnetmod::orm::data_permission_interceptor<T> dept_interceptor{
        to_orm_data_permission_scope(scope),
        dialect,
        enforce_insert,
        std::move(mapped_table)
    };
    return dept_interceptor.apply(operation, std::move(statement));
}

namespace detail {

[[nodiscard]] inline auto find_clause_case_insensitive(std::string_view sql, std::string_view needle)
    -> std::size_t
{
    if (needle.empty() || sql.size() < needle.size())
        return std::string_view::npos;
    int paren_depth = 0;
    bool in_single_quote = false;
    for (std::size_t i = 0; i + needle.size() <= sql.size(); ++i)
    {
        const char ch = sql[i];
        if (ch == '\'')
        {
            in_single_quote = !in_single_quote;
            continue;
        }
        if (in_single_quote)
            continue;
        if (ch == '(')
        {
            ++paren_depth;
            continue;
        }
        if (ch == ')')
        {
            if (paren_depth > 0)
                --paren_depth;
            continue;
        }
        if (paren_depth != 0)
            continue;

        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j)
        {
            if (std::toupper(static_cast<unsigned char>(sql[i + j])) !=
                std::toupper(static_cast<unsigned char>(needle[j])))
            {
                match = false;
                break;
            }
        }
        if (match)
            return i;
    }
    return std::string_view::npos;
}

[[nodiscard]] inline auto next_placeholder(cnetmod::orm::sql_dialect dialect, std::size_t& pg_index)
    -> std::string
{
    if (dialect == cnetmod::orm::sql_dialect::postgresql)
        return std::format("${}", ++pg_index);
    return "?";
}

[[nodiscard]] inline auto build_in_predicate(
    std::string_view qualified_col,
    std::span<const std::int64_t> ids,
    cnetmod::orm::sql_dialect dialect,
    std::size_t& pg_index,
    std::vector<cnetmod::orm::param_value>& params) -> std::string
{
    if (ids.empty())
        return "1 = 0";
    if (ids.size() == 1)
    {
        params.push_back(cnetmod::orm::param_value::from_int(ids.front()));
        return std::format("{} = {}", qualified_col, next_placeholder(dialect, pg_index));
    }
    std::string expr = std::format("{} IN (", qualified_col);
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        if (i > 0)
            expr.append(", ");
        params.push_back(cnetmod::orm::param_value::from_int(ids[i]));
        expr.append(next_placeholder(dialect, pg_index));
    }
    expr.push_back(')');
    return expr;
}

} // namespace detail

struct join_rls_target
{
    std::string primary_alias; ///< Alias of the primary table (e.g. "o")
    std::string tenant_column{"tenant_id"};
    std::string dept_column{"dept_id"};
    std::string owner_column{"owner_id"};
    /// Optional joined table aliases that also hold tenant_id.
    /// Wrapped as `(alias.tenant_id IS NULL OR alias.tenant_id IN (...))` to preserve LEFT JOIN semantics.
    std::vector<std::string> left_joined_tenant_aliases{};
};

/**
 * @brief Explicit multi-table JOIN dual-axis RLS injector for complex XML / reporting queries
 *        across BOTH MySQL (`?`) and PostgreSQL (`$1..$N`) dialects.
 *
 * Injects tenant + department/owner predicates strictly before top-level
 * GROUP BY / HAVING / ORDER BY / LIMIT / OFFSET clauses, preserving LEFT JOIN nullability.
 */
[[nodiscard]] inline auto apply_join_dual_axis_rls(
    cnetmod::orm::intercepted_statement statement,
    const hierarchy_scope& scope,
    const join_rls_target& target,
    cnetmod::orm::sql_dialect dialect = cnetmod::orm::sql_dialect::mysql)
    -> std::expected<cnetmod::orm::intercepted_statement, std::string>
{
    if (target.primary_alias.empty())
        return std::unexpected{"join_rls_target::primary_alias must not be empty"};

    std::size_t pg_index = statement.parameters.size();
    std::vector<cnetmod::orm::param_value> injected_params;
    std::vector<std::string> predicates;

    // 1. Primary table tenant pyramid predicate
    const auto primary_tenant_col = std::format("{}.{}", target.primary_alias, target.tenant_column);
    predicates.push_back(
        detail::build_in_predicate(
            primary_tenant_col,
            scope.readable_tenant_ids(),
            dialect,
            pg_index,
            injected_params));

    // 2. Joined tenant tables (NULL-safe so LEFT JOIN does not silently degrade to INNER JOIN)
    for (const auto& alias : target.left_joined_tenant_aliases)
    {
        if (alias.empty())
            continue;
        const auto col = std::format("{}.{}", alias, target.tenant_column);
        const auto in_expr = detail::build_in_predicate(
            col,
            scope.readable_tenant_ids(),
            dialect,
            pg_index,
            injected_params);
        predicates.push_back(std::format("({} IS NULL OR {})", col, in_expr));
    }

    // 3. Primary table department / owner pyramid predicate
    switch (scope.data_scope())
    {
        case hierarchy_data_scope::all:
            break;
        case hierarchy_data_scope::dept_and_children:
        case hierarchy_data_scope::dept_only:
        case hierarchy_data_scope::custom: {
            const auto col = std::format("{}.{}", target.primary_alias, target.dept_column);
            predicates.push_back(
                detail::build_in_predicate(
                    col,
                    scope.readable_dept_ids(),
                    dialect,
                    pg_index,
                    injected_params));
            break;
        }
        case hierarchy_data_scope::self_only: {
            const auto col = std::format("{}.{}", target.primary_alias, target.owner_column);
            injected_params.push_back(cnetmod::orm::param_value::from_int(scope.user_id()));
            predicates.push_back(std::format("{} = {}", col, detail::next_placeholder(dialect, pg_index)));
            break;
        }
    }

    std::string combined;
    for (std::size_t i = 0; i < predicates.size(); ++i)
    {
        if (i > 0)
            combined.append(" AND ");
        combined.append(predicates[i]);
    }

    // Locate top-level tail clause boundary (GROUP BY / HAVING / ORDER BY / LIMIT / OFFSET)
    std::size_t insert_pos = statement.sql.size();
    for (const std::string_view tail : {" GROUP BY ", " HAVING ", " ORDER BY ", " LIMIT ", " OFFSET "})
    {
        const auto pos = detail::find_clause_case_insensitive(statement.sql, tail);
        if (pos != std::string_view::npos && pos < insert_pos)
            insert_pos = pos;
    }

    // Insert bound parameters at the exact positional index for MySQL `?` placeholders
    // (before any HAVING / ORDER BY / LIMIT ? OFFSET ? parameters), or append for PG `$N`.
    if (dialect == cnetmod::orm::sql_dialect::mysql)
    {
        std::size_t prefix_qmarks = 0;
        bool in_sq = false;
        for (std::size_t i = 0; i < insert_pos; ++i)
        {
            if (statement.sql[i] == '\'')
                in_sq = !in_sq;
            else if (!in_sq && statement.sql[i] == '?')
                ++prefix_qmarks;
        }
        const auto clamped = std::min(prefix_qmarks, statement.parameters.size());
        statement.parameters.insert(
            statement.parameters.begin() + static_cast<std::ptrdiff_t>(clamped),
            std::make_move_iterator(injected_params.begin()),
            std::make_move_iterator(injected_params.end()));
    }
    else
    {
        statement.parameters.insert(
            statement.parameters.end(),
            std::make_move_iterator(injected_params.begin()),
            std::make_move_iterator(injected_params.end()));
    }

    const auto where_pos = detail::find_clause_case_insensitive(
        std::string_view{statement.sql}.substr(0, insert_pos),
        " WHERE ");

    std::string rewritten;
    rewritten.reserve(statement.sql.size() + combined.size() + 32);
    if (where_pos != std::string_view::npos)
    {
        const auto cond_start = where_pos + 7; // after " WHERE "
        rewritten.append(statement.sql.substr(0, cond_start));
        rewritten.push_back('(');
        rewritten.append(statement.sql.substr(cond_start, insert_pos - cond_start));
        rewritten.append(") AND (");
        rewritten.append(combined);
        rewritten.push_back(')');
        rewritten.append(statement.sql.substr(insert_pos));
    }
    else
    {
        rewritten.append(statement.sql.substr(0, insert_pos));
        rewritten.append(" WHERE ");
        rewritten.append(combined);
        rewritten.append(statement.sql.substr(insert_pos));
    }
    statement.sql = std::move(rewritten);
    return statement;
}

} // namespace cnetboot::framework::saas
