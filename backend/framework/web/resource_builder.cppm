module;

#include <cnetmod/json_codec.hpp>

/**
 * @brief Policy-driven declarative CRUD & composable resource engine.
 *
 * Combines compile-time field-level read/write/filter whitelists (zero macros),
 * mandatory tenant row-level security (RLS), RBAC permission derivation,
 * compile-time OpenAPI 3.1 schema reflection, and zero-cliff evolution via
 * per-operation overrides and entity/collection custom actions.
 */
export module cnetboot.framework.web.resource_builder;
import cnetboot.framework.web.resource_routes;
import cnetboot.framework.web.resource_crud;

export import cnetboot.framework.web.resource_firewall;

import std;
import cnetboot.framework.web.resource_access;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.saas.hierarchy_scope;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.query;
import cnetboot.framework.web.wire;
import cnetboot.framework.web.schema_reflect;

export namespace cnetboot::framework::web {

/**
 * @brief Composable builder that mounts standard CRUD endpoints from a compile-time
 *        policy Spec while allowing per-operation overrides (e.g. XML Mapper list queries
 *        or soft-delete) and entity/collection custom actions without leaving the engine.
 */
template <typename Spec, typename Store>
class [[nodiscard]] resource_builder
{
public:
    using entity_type = typename Spec::entity;
    using id_type = std::remove_cvref_t<detail::member_value_t<Spec::id_field>>;

    static_assert(std::is_aggregate_v<entity_type>, "resource_builder requires an aggregate entity type");
    static_assert(
        resource_store<Store, entity_type, id_type>,
        "Store must satisfy cnetboot::framework::web::resource_store<Store, Entity, IdT>");
    static_assert(
        requires(Store& store, entity_type row) { store.save(std::move(row), false); } ||
            requires(Store& store, std::string_view tenant, const id_type& id) {
                store.patch(
                    tenant,
                    id,
                    [](entity_type&) -> std::optional<cnetboot::framework::error::error_code> {
                        return {};
                    },
                    []<auto>() { return false; });
            },
        "Resource updates require save() or patch()");
    static_assert(
        !detail::contains_field_v<decltype(Spec::writable), Spec::tenant_field>,
        "Spec::tenant_field must never be in Spec::writable (row-level security violation)");
    static_assert(
        !detail::contains_field_v<decltype(Spec::writable), Spec::id_field>,
        "Spec::id_field must never be in Spec::writable (primary key immutability violation)");

    using custom_op_fn = detail::resource_crud_options::custom_op_fn;
    using mutation_op_fn = detail::resource_crud_options::mutation_op_fn;

private:
    using routes = detail::resource_routes<Spec>;
    using error_code = cnetboot::framework::error::error_code;
    api_router& api_;
    std::shared_ptr<Store> store_;
    detail::resource_crud_options options_;

    resource_builder(api_router& api, std::shared_ptr<Store> store)
        : api_{api},
          store_{std::move(store)}
    {}

public:
    template <class Configure>
    static void bind(api_router& api, std::shared_ptr<Store> store, Configure&& configure)
    {
        if (store && !api.capsules())
            throw std::invalid_argument("Resource service requires a tenant capsule store");
        resource_builder builder{api, std::move(store)};
        std::invoke(configure, builder);
        detail::resource_crud<Spec, Store>{api, std::move(builder.store_), std::move(builder.options_)}
            .mount();
    }

    /// Restricts mounted standard CRUD endpoints to the given bitmask.
    auto only(crud_op mask) noexcept -> resource_builder&
    {
        options_.enabled_ops = mask;
        return *this;
    }

    /// Disables one or more standard CRUD endpoints.
    auto without(crud_op mask) noexcept -> resource_builder&
    {
        options_.enabled_ops = options_.enabled_ops & (~mask);
        return *this;
    }

    /// Customizes per-endpoint pagination limits (max_size, max_page, max_offset).
    auto page_bounds(cnetboot::framework::pagination::page_bounds bounds) noexcept -> resource_builder&
    {
        options_.page_bounds = bounds;
        return *this;
    }

    /// When enabled, oversized or malformed pagination returns 400 instead of clamping.
    auto strict_pagination(bool enabled = true) noexcept -> resource_builder&
    {
        options_.strict_pagination = enabled;
        return *this;
    }

    /// Replaces the default GET list handler (e.g. delegating to a custom XML Mapper query).
    auto override_list(custom_op_fn fn) -> resource_builder&
    {
        options_.list_override = std::move(fn);
        return *this;
    }

    /// Replaces the default POST create handler.
    auto override_create(mutation_op_fn fn) -> resource_builder&
    {
        options_.create_override = std::move(fn);
        return *this;
    }

    /// Replaces the default GET /:id handler.
    auto override_read(custom_op_fn fn) -> resource_builder&
    {
        options_.read_override = std::move(fn);
        return *this;
    }

    /// Replaces the default PATCH /:id handler.
    auto override_update(mutation_op_fn fn) -> resource_builder&
    {
        options_.update_override = std::move(fn);
        return *this;
    }

    /// Replaces the default DELETE /:id handler (e.g. soft-delete + outbox event).
    auto override_delete(custom_op_fn fn) -> resource_builder&
    {
        options_.delete_override = std::move(fn);
        return *this;
    }

    /**
     * @brief Registers a tenant-isolated entity-level custom action with a typed JSON body.
     *
     * Automatically prepends Spec::base_path, attaches "{perm_prefix}:{action_perm}",
     * parses ":id", loads the entity under current tenant RLS (returning 404 on mismatch),
     * decodes ReqDto, and reflects both ReqDto and RespDto into OpenAPI 3.1.
     */
    template <typename ReqDto, typename Handler>
    auto member_action(
        std::string method,
        std::string suffix,
        std::string action_perm,
        Handler&& handler,
        std::string summary = {}) -> resource_builder&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&,
            const cnetboot::framework::saas::tenant_scope&,
            const entity_type&,
            const ReqDto&>>;

        auto spec = routes::action_spec("member", method, suffix, action_perm, std::move(summary));
        api_.bind_unary<ReqDto>(
            method,
            std::move(spec),
            [capsules = api_.capsules(), store = store_, fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req,
                const ReqDto& body) -> cnetmod::task<typed_api_result<RespT>> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};
                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                const auto found = co_await store->find(scope->tenant_id(), *id);
                if (!found)
                    co_return std::unexpected{found.error()};
                if (!found->has_value())
                    co_return std::unexpected{error_code::request_not_found};
                if (const auto err =
                        detail::resource_access<Spec>::check_hierarchy_access(req, **found, true))
                    co_return std::unexpected{*err};
                co_return co_await fn(*scope, **found, body);
            });
        return *this;
    }

    /// Collection actions use the same unary pipeline and permission metadata as CRUD.
    template <typename Handler>
    auto collection_action(
        std::string method,
        std::string suffix,
        std::string action_perm,
        Handler&& handler,
        std::string summary = {}) -> resource_builder&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&,
            const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>>;
        auto spec = routes::action_spec("collection", method, suffix, action_perm, std::move(summary));
        api_.bind_unary<wire::empty_request>(
            method,
            std::move(spec),
            [capsules = api_.capsules(), fn = std::forward<Handler>(handler)](
                cnetmod::http::request_context& req,
                const wire::empty_request&) -> cnetmod::task<typed_api_result<RespT>> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};
                co_return co_await fn(*scope, req);
            });
        return *this;
    }
};

} // namespace cnetboot::framework::web
