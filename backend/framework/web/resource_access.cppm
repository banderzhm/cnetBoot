export module cnetboot.framework.web.resource_access;

import std;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.resource_firewall;

export namespace cnetboot::framework::web::detail {

template <class Spec>
class resource_access
{
    using entity_type = typename Spec::entity;
    using error_code = cnetboot::framework::error::error_code;

    [[nodiscard]] static auto extract_row_tenant_id(
        const entity_type& row,
        const cnetboot::framework::saas::hierarchy_scope& hscope) noexcept -> std::int64_t
    {
        using TenantT = std::remove_cvref_t<detail::member_value_t<Spec::tenant_field>>;
        if constexpr (std::integral<TenantT>)
            return static_cast<std::int64_t>(row.*Spec::tenant_field);
        else
            return (row.*Spec::tenant_field == hscope.tenant_key()) ? hscope.tenant_id() : -1;
    }

    [[nodiscard]] static auto extract_row_dept_id(const entity_type& row) noexcept -> std::int64_t
    {
        if constexpr (requires { Spec::dept_field; })
            return static_cast<std::int64_t>(row.*Spec::dept_field);
        else
            return 0;
    }

    [[nodiscard]] static auto extract_row_owner_id(const entity_type& row) noexcept -> std::int64_t
    {
        if constexpr (requires { Spec::owner_field; })
            return static_cast<std::int64_t>(row.*Spec::owner_field);
        else
            return 0;
    }

public:
    /// Dual-axis hierarchy guard when a request carries saas::hierarchy_scope:
    /// - unreadable row -> 404 request_not_found (prevents existence oracle)
    /// - readable but non-writable row -> 403 auth_forbidden (e.g. HQ auditor writing subsidiary)
    [[nodiscard]] static auto check_hierarchy_access(
        const cnetmod::http::request_context& req,
        const entity_type& row,
        bool require_write) noexcept -> std::optional<cnetboot::framework::error::error_code>
    {
        const auto* hscope = req.scope().find<cnetboot::framework::saas::hierarchy_scope>();
        if (hscope == nullptr)
            return std::nullopt;
        const auto r_tenant = extract_row_tenant_id(row, *hscope);
        const auto r_dept = extract_row_dept_id(row);
        const auto r_owner = extract_row_owner_id(row);
        if (!hscope->can_read(r_tenant, r_dept, r_owner))
            return error_code::request_not_found;
        if (require_write && !hscope->can_write(r_tenant, r_dept, r_owner))
            return cnetboot::framework::error::error_code::auth_forbidden;
        return std::nullopt;
    }

    static void stamp_hierarchy_fields(
        entity_type& entity,
        const cnetmod::http::request_context& req,
        const cnetboot::framework::saas::tenant_scope& scope)
    {
        using TenantT = std::remove_cvref_t<detail::member_value_t<Spec::tenant_field>>;
        const auto* hscope = req.scope().find<cnetboot::framework::saas::hierarchy_scope>();
        if constexpr (std::integral<TenantT>)
        {
            if (hscope != nullptr)
                entity.*Spec::tenant_field = static_cast<TenantT>(hscope->tenant_id());
        }
        else
        {
            entity.*Spec::tenant_field = std::string{scope.tenant_id()};
        }
        if (hscope != nullptr)
        {
            if constexpr (requires { Spec::dept_field; })
            {
                using DeptT = std::remove_cvref_t<detail::member_value_t<Spec::dept_field>>;
                entity.*Spec::dept_field = static_cast<DeptT>(hscope->dept_id());
            }
            if constexpr (requires { Spec::owner_field; })
            {
                using OwnerT = std::remove_cvref_t<detail::member_value_t<Spec::owner_field>>;
                entity.*Spec::owner_field = static_cast<OwnerT>(hscope->user_id());
            }
        }
    }
};

} // namespace cnetboot::framework::web::detail
