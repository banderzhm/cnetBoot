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
[[nodiscard]] inline auto to_orm_tenant_scope(const hierarchy_scope& scope)
    -> cnetmod::orm::tenant_scope
{
    return cnetmod::orm::tenant_scope{
        .tenant_id = scope.tenant_id(),
        .readable_tenant_ids = {scope.readable_tenant_ids().begin(),
                                scope.readable_tenant_ids().end()},
        .writable_tenant_ids = {scope.writable_tenant_ids().begin(),
                                scope.writable_tenant_ids().end()},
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
        out.partition_ids.assign(
            scope.readable_dept_ids().begin(), scope.readable_dept_ids().end());
        out.writable_partition_ids = std::vector<std::int64_t>{
            scope.writable_dept_ids().begin(), scope.writable_dept_ids().end()};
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
[[nodiscard]] auto apply_dual_axis_rls(cnetmod::orm::sql_operation operation,
    cnetmod::orm::intercepted_statement statement,
    const hierarchy_scope& scope,
    cnetmod::orm::sql_dialect dialect = cnetmod::orm::sql_dialect::mysql,
    bool enforce_insert = true,
    std::string mapped_table = {})
    -> std::expected<cnetmod::orm::intercepted_statement, std::string>
{
    const auto& meta = cnetmod::orm::model_traits<T>::meta();
    const auto table_name = mapped_table.empty() ? meta.table_name
                                                 : std::string_view{mapped_table};

    // Axis 1: Tenant Pyramid RLS (multi_tenant)
    for (const auto& field : meta.fields)
    {
        if (cnetmod::orm::has_flag(field.col.flags, cnetmod::orm::col_flag::tenant_id))
        {
            auto tenant_checked = cnetmod::orm::apply_tenant_scope(
                operation, std::move(statement), table_name,
                field.col.column_name, to_orm_tenant_scope(scope), dialect);
            if (!tenant_checked)
                return std::unexpected{std::move(tenant_checked.error())};
            statement = std::move(*tenant_checked);
            break;
        }
    }

    // Axis 2: Department / Owner Pyramid RLS (data_permission)
    cnetmod::orm::data_permission_interceptor<T> dept_interceptor{
        to_orm_data_permission_scope(scope), dialect, enforce_insert, std::move(mapped_table)};
    return dept_interceptor.apply(operation, std::move(statement));
}

} // namespace cnetboot::framework::saas
