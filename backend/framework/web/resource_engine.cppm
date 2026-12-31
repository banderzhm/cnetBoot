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
export module cnetboot.framework.web.resource_engine;

export import cnetboot.framework.web.resource_firewall;

import std;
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

    static_assert(std::is_aggregate_v<entity_type>,
        "resource_builder requires an aggregate entity type");
    static_assert(resource_store<Store, entity_type, id_type>,
        "Store must satisfy cnetboot::framework::web::resource_store<Store, Entity, IdT>");
    static_assert(!detail::contains_field_v<decltype(Spec::writable), Spec::tenant_field>,
        "Spec::tenant_field must never be in Spec::writable (row-level security violation)");
    static_assert(!detail::contains_field_v<decltype(Spec::writable), Spec::id_field>,
        "Spec::id_field must never be in Spec::writable (primary key immutability violation)");

    using custom_op_fn = std::function<cnetmod::task<api_result>(
        const cnetboot::framework::saas::tenant_scope&, cnetmod::http::request_context&)>;

    using mutation_op_fn = std::function<cnetmod::task<api_result>(
        const cnetboot::framework::saas::tenant_scope&, cnetmod::http::request_context&,
        const cnetmod::json::document&)>;

    resource_builder(api_router& api, std::shared_ptr<Store> store, bool offline = false)
        : api_{&api},
          store_{std::move(store)}
    {
        if (!store_ && !offline)
            throw std::invalid_argument{"resource_builder requires a non-null store"};
    }

    /// Restricts mounted standard CRUD endpoints to the given bitmask.
    auto only(crud_op mask) noexcept -> resource_builder&
    {
        enabled_ops_ = mask;
        return *this;
    }

    /// Disables one or more standard CRUD endpoints.
    auto without(crud_op mask) noexcept -> resource_builder&
    {
        enabled_ops_ = enabled_ops_ & (~mask);
        return *this;
    }

    /// Customizes per-endpoint pagination limits (max_size, max_page, max_offset).
    auto page_bounds(cnetboot::framework::pagination::page_bounds bounds) noexcept
        -> resource_builder&
    {
        page_bounds_ = bounds;
        return *this;
    }

    /// When enabled, oversized or malformed pagination returns 400 instead of clamping.
    auto strict_pagination(bool enabled = true) noexcept -> resource_builder&
    {
        strict_pagination_ = enabled;
        return *this;
    }

    /// Replaces the default GET list handler (e.g. delegating to a custom XML Mapper query).
    auto override_list(custom_op_fn fn) -> resource_builder&
    {
        list_override_ = std::move(fn);
        return *this;
    }

    /// Replaces the default POST create handler.
    auto override_create(custom_op_fn fn) -> resource_builder&
    {
        return override_create([fn = std::move(fn)](const auto& scope, auto& req, const auto&) {
            return fn(scope, req);
        });
    }

    auto override_create(mutation_op_fn fn) -> resource_builder&
    {
        create_override_ = std::move(fn);
        return *this;
    }

    /// Replaces the default GET /:id handler.
    auto override_read(custom_op_fn fn) -> resource_builder&
    {
        read_override_ = std::move(fn);
        return *this;
    }

    /// Replaces the default PATCH /:id handler.
    auto override_update(custom_op_fn fn) -> resource_builder&
    {
        return override_update([fn = std::move(fn)](const auto& scope, auto& req, const auto&) {
            return fn(scope, req);
        });
    }

    auto override_update(mutation_op_fn fn) -> resource_builder&
    {
        update_override_ = std::move(fn);
        return *this;
    }

    /// Replaces the default DELETE /:id handler (e.g. soft-delete + outbox event).
    auto override_delete(custom_op_fn fn) -> resource_builder&
    {
        delete_override_ = std::move(fn);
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
    auto member_action(std::string method, std::string suffix,
        std::string action_perm, Handler&& handler,
        std::string summary = {}) -> resource_builder&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&,
            const entity_type&, const ReqDto&>>;

        auto spec = action_spec(method, suffix, action_perm, std::move(summary));
        pending_custom_.push_back([api = api_, store = store_, method = std::move(method),
            spec = std::move(spec), fn = std::forward<Handler>(handler)]() mutable {
            api->bind_unary<ReqDto>(method, std::move(spec),
                [capsules = api->capsules(), store, fn = std::move(fn)](
                    cnetmod::http::request_context& req, const ReqDto& body)
                    -> cnetmod::task<typed_api_result<RespT>>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) co_return std::unexpected{scope.error()};
                    const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                    if (!id) co_return std::unexpected{error_code::request_invalid_argument};
                    const auto found = co_await store->find(scope->tenant_id(), *id);
                    if (!found) co_return std::unexpected{found.error()};
                    if (!found->has_value()) co_return std::unexpected{error_code::request_not_found};
                    if (const auto err = check_hierarchy_access(req, **found, true))
                        co_return std::unexpected{*err};
                    co_return co_await fn(*scope, **found, body);
                });
        });
        return *this;
    }

    /// Collection actions use the same unary pipeline and permission metadata as CRUD.
    template <typename Handler>
    auto collection_action(std::string method, std::string suffix,
        std::string action_perm, Handler&& handler,
        std::string summary = {}) -> resource_builder&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>>;
        auto spec = action_spec(method, suffix, action_perm, std::move(summary));
        pending_custom_.push_back([api = api_, method = std::move(method),
            spec = std::move(spec), fn = std::forward<Handler>(handler)]() mutable {
            api->bind_unary<wire::empty_request>(method, std::move(spec),
                [capsules = api->capsules(), fn = std::move(fn)](
                    cnetmod::http::request_context& req, const wire::empty_request&)
                    -> cnetmod::task<typed_api_result<RespT>>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) co_return std::unexpected{scope.error()};
                    co_return co_await fn(*scope, req);
                });
        });
        return *this;
    }

    /// Commits all enabled standard CRUD endpoints and custom actions to the router.
    void mount()
    {
        const std::string base{Spec::base_path};
        const std::string item_path = std::format("{}/:id", base);
        auto capsules = api_->capsules();

        // Mount collection-level custom actions first so static paths (e.g. /stats)
        // are registered ahead of dynamic /:id routes.
        for (auto& register_fn : pending_custom_)
            register_fn();
        pending_custom_.clear();

        if (has_op(enabled_ops_, crud_op::create))
            mount_create(base, capsules);
        if (has_op(enabled_ops_, crud_op::list))
            mount_list(base, capsules);
        if (has_op(enabled_ops_, crud_op::read))
            mount_read(item_path, capsules);
        if (has_op(enabled_ops_, crud_op::update))
            mount_update(item_path, capsules);
        if (has_op(enabled_ops_, crud_op::del))
            mount_delete(item_path, capsules);
    }

private:
    [[nodiscard]] static auto extract_row_tenant_id(const entity_type& row,
        const cnetboot::framework::saas::hierarchy_scope& hscope) noexcept -> std::int64_t
    {
        using TenantT = std::remove_cvref_t<detail::member_value_t<Spec::tenant_field>>;
        if constexpr (std::integral<TenantT>)
            return static_cast<std::int64_t>(row.*Spec::tenant_field);
        else
            return (row.*Spec::tenant_field == hscope.tenant_key()) ? hscope.tenant_id() : -1;
    }

    [[nodiscard]] static auto extract_row_dept_id(const entity_type& row) noexcept
        -> std::int64_t
    {
        if constexpr (requires { Spec::dept_field; })
            return static_cast<std::int64_t>(row.*Spec::dept_field);
        else
            return 0;
    }

    [[nodiscard]] static auto extract_row_owner_id(const entity_type& row) noexcept
        -> std::int64_t
    {
        if constexpr (requires { Spec::owner_field; })
            return static_cast<std::int64_t>(row.*Spec::owner_field);
        else
            return 0;
    }

    /// Dual-axis hierarchy guard when a request carries saas::hierarchy_scope:
    /// - unreadable row -> 404 request_not_found (prevents existence oracle)
    /// - readable but non-writable row -> 403 auth_forbidden (e.g. HQ auditor writing subsidiary)
    [[nodiscard]] static auto check_hierarchy_access(
        const cnetmod::http::request_context& req,
        const entity_type& row, bool require_write) noexcept
        -> std::optional<cnetboot::framework::error::error_code>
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

    static void stamp_hierarchy_fields(entity_type& entity,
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

    [[nodiscard]] static auto make_perm(std::string_view action) -> std::string
    {
        if (Spec::perm_prefix.empty())
            return {};
        return std::format("{}:{}", Spec::perm_prefix, action);
    }

    using error_code = cnetboot::framework::error::error_code;
    using empty = wire::empty_request;
    using mutation = detail::resource_message<Spec, true>;
    using projection = detail::resource_message<Spec, false>;
    using document = cnetmod::json::document;

    static auto action_spec(std::string_view method, std::string_view suffix,
        std::string_view permission, std::string summary) -> api_route_spec
    {
        auto path = std::string{Spec::base_path} + std::string{suffix};
        if (summary.empty()) summary = std::format("{} {}", method, path);
        if (suffix.starts_with("/:id/")) suffix.remove_prefix(4);
        if (suffix.starts_with('/')) suffix.remove_prefix(1);
        std::string action{suffix};
        for (auto& ch : action)
            if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
        if (action.empty()) throw std::invalid_argument("Missing resource action name");
        return {.path = std::move(path), .summary = std::move(summary),
            .operation_id = std::format("{}_{}", Spec::tag, action),
            .tag = std::string{Spec::tag}, .permission = make_perm(permission),
            .rpc_operation = std::format("{}_{}", detail::resource_name<Spec>(), action)};
    }

    static auto crud_spec(const std::string& path, std::string_view action, std::string summary,
        std::optional<document> request, std::optional<document> response,
        std::vector<openapi_parameter> params = {}) -> api_route_spec
    {
        return {.path = path, .summary = std::move(summary),
            .operation_id = std::format("{}_{}", Spec::tag, action),
            .tag = std::string{Spec::tag}, .permission = make_perm(action),
            .parameters = std::move(params), .request_schema = std::move(request),
            .response_schema = std::move(response),
            .rpc_operation = std::format("{}_{}", detail::resource_name<Spec>(), action)};
    }

    template<class Body, class Input = wire::message<Body>, class Fn>
    void bind_override(std::string_view method, api_route_spec spec, Fn fn)
    {
        api_->bind_unary<Body, Input>(method, std::move(spec),
            [capsules = api_->capsules(), fn = std::move(fn)](
                cnetmod::http::request_context& req, const Body& body) -> cnetmod::task<api_result>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};
                if constexpr (std::same_as<Body, document>)
                    co_return co_await fn(*scope, req, body);
                else
                    co_return co_await fn(*scope, req);
            });
    }

    void mount_create(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = crud_spec(path, "create",
            std::format("Create {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, false),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (create_override_)
        {
            bind_override<document, mutation>("POST", std::move(spec), std::move(create_override_));
            return;
        }

        auto store = store_;
        api_->bind_unary<document, mutation, projection>("POST", std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req, const document& body) -> cnetmod::task<api_result>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};

                entity_type entity{};
                if (!detail::apply_writable_fields(entity, body, Spec::writable))
                    co_return std::unexpected{error_code::request_invalid_argument};
                // Enforce tenant & hierarchy RLS unconditionally on create.
                stamp_hierarchy_fields(entity, req, *scope);

                const auto saved = co_await store->save(std::move(entity), true);
                if (!saved) co_return std::unexpected{saved.error()};
                co_return detail::project_fields(*saved, Spec::readable);
            });
    }

    void mount_list(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto page_schema = cnetmod::json::object({
            {"type", "object"},
            {"properties", cnetmod::json::object({
                {"items", cnetmod::json::object({
                    {"type", "array"},
                    {"items", detail::schema_for_fields<entity_type>(Spec::readable, false)},
                })},
                {"total", cnetmod::json::object({{"type", "integer"}})},
                {"page", cnetmod::json::object({{"type", "integer"}})},
                {"pageSize", cnetmod::json::object({{"type", "integer"}})},
            })},
        });
        auto spec = crud_spec(path, "list",
            std::format("List {}", Spec::tag),
            std::nullopt, std::move(page_schema),
            detail::query_params_for_fields<entity_type>(Spec::filterable));

        if (list_override_)
        {
            bind_override<empty>("GET", std::move(spec), std::move(list_override_));
            return;
        }

        auto store = store_;
        const auto bounds = page_bounds_;
        const bool strict = strict_pagination_;
        api_->bind_unary<empty, wire::message<empty>, detail::resource_page<Spec>>("GET", std::move(spec),
            [capsules, store = std::move(store), bounds, strict](
                cnetmod::http::request_context& req, const wire::empty_request&) -> cnetmod::task<api_result>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};

                const auto raw = route_query(req);
                cnetboot::framework::pagination::page_request parsed_page{};
                if (strict)
                {
                    const auto checked = query::strict_page(raw, bounds);
                    if (!checked) co_return std::unexpected{checked.error()};
                    parsed_page = *checked;
                }
                else
                {
                    parsed_page = query::page(raw, bounds);
                }

                resource_query q{
                    .page = parsed_page,
                    .filters = detail::extract_whitelisted_filters<entity_type>(
                        raw, Spec::filterable),
                };

                const auto page = co_await store->list(scope->tenant_id(), q);
                if (!page) co_return std::unexpected{page.error()};

                auto items = cnetmod::json::array();
                items.get_array().reserve(page->items.size());
                for (const auto& row : page->items)
                    items.get_array().push_back(detail::project_fields(row, Spec::readable));

                co_return cnetmod::json::object({
                    {"items", std::move(items)},
                    {"total", page->total},
                    {"page", page->page},
                    {"pageSize", page->page_size},
                });
            });
    }

    void mount_read(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = crud_spec(path, "read",
            std::format("Get {} by ID", Spec::tag),
            std::nullopt,
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (read_override_)
        {
            bind_override<empty>("GET", std::move(spec), std::move(read_override_));
            return;
        }

        auto store = store_;
        api_->bind_unary<empty, wire::message<empty>, projection>("GET", std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req, const wire::empty_request&) -> cnetmod::task<api_result>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};

                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                const auto found = co_await store->find(scope->tenant_id(), *id);
                if (!found) co_return std::unexpected{found.error()};
                if (!found->has_value())
                    co_return std::unexpected{error_code::request_not_found};
                if (const auto err = check_hierarchy_access(req, **found, false))
                    co_return std::unexpected{*err};
                co_return detail::project_fields(**found, Spec::readable);
            });
    }

    void mount_update(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = crud_spec(path, "update",
            std::format("Update {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, true),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (update_override_)
        {
            bind_override<document, mutation>("PATCH", std::move(spec), std::move(update_override_));
            return;
        }

        auto store = store_;
        api_->bind_unary<document, mutation, projection>("PATCH", std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req, const document& body) -> cnetmod::task<api_result>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};

                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                const auto found = co_await store->find(scope->tenant_id(), *id);
                if (!found) co_return std::unexpected{found.error()};
                if (!found->has_value())
                    co_return std::unexpected{error_code::request_not_found};
                if (const auto err = check_hierarchy_access(req, **found, true))
                    co_return std::unexpected{*err};

                entity_type updated = **found;
                if (!detail::apply_writable_fields(updated, body, Spec::writable))
                    co_return std::unexpected{error_code::request_invalid_argument};
                // Re-assert tenant RLS invariants after patch.
                using TenantT = std::remove_cvref_t<detail::member_value_t<Spec::tenant_field>>;
                if constexpr (std::same_as<TenantT, std::string>)
                    updated.*Spec::tenant_field = std::string{scope->tenant_id()};
                else
                    updated.*Spec::tenant_field = (**found).*Spec::tenant_field;

                const auto saved = co_await store->save(std::move(updated), false);
                if (!saved) co_return std::unexpected{saved.error()};
                co_return detail::project_fields(*saved, Spec::readable);
            });
    }

    void mount_delete(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = crud_spec(path, "delete",
            std::format("Delete {}", Spec::tag),
            std::nullopt,
            cnetmod::json::object({
                {"type", "object"},
                {"properties", cnetmod::json::object({
                    {"success", cnetmod::json::object({{"type", "boolean"}})},
                })},
            }));

        if (delete_override_)
        {
            bind_override<empty>("DELETE", std::move(spec), std::move(delete_override_));
            return;
        }

        auto store = store_;
        api_->bind_unary<empty, wire::message<empty>, void>("DELETE", std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req, const wire::empty_request&) -> cnetmod::task<typed_api_result<void>>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) co_return std::unexpected{scope.error()};

                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                if (req.scope().find<cnetboot::framework::saas::hierarchy_scope>() != nullptr)
                {
                    const auto existing = co_await store->find(scope->tenant_id(), *id);
                    if (!existing) co_return std::unexpected{existing.error()};
                    if (!existing->has_value())
                        co_return std::unexpected{error_code::request_not_found};
                    if (const auto err = check_hierarchy_access(req, **existing, true))
                        co_return std::unexpected{*err};
                }
                const auto removed = co_await store->remove(scope->tenant_id(), *id);
                if (!removed) co_return std::unexpected{removed.error()};
                if (!*removed)
                    co_return std::unexpected{error_code::request_not_found};
                co_return typed_api_result<void>{};
            });
    }

    api_router* api_;
    std::shared_ptr<Store> store_;
    crud_op enabled_ops_{crud_op::all};
    cnetboot::framework::pagination::page_bounds page_bounds_{};
    bool strict_pagination_{false};
    custom_op_fn list_override_;
    mutation_op_fn create_override_;
    custom_op_fn read_override_;
    mutation_op_fn update_override_;
    custom_op_fn delete_override_;
    std::vector<std::function<void()>> pending_custom_;
};

/// Factory function to start composing a declarative resource on an api_router.
template <typename Spec, typename Store>
[[nodiscard]] auto resource(api_router& api, std::shared_ptr<Store> store)
    -> resource_builder<Spec, Store>
{
    return resource_builder<Spec, Store>{api, std::move(store)};
}

// One binding declaration for both live DI services and offline DTO metadata.
template<class Service>
class service_api
{
    api_router api_;
    std::shared_ptr<Service> service_;
    bool offline_;
public:
    service_api(api_router api, std::shared_ptr<Service> service, bool offline = false)
        : api_{std::move(api)}, service_{std::move(service)}, offline_{offline}
    {
        if (!service_ && !offline_) throw std::invalid_argument("Missing live service");
    }

    auto crud() -> service_api& requires requires { typename Service::resource_spec; }
    {
        return crud<typename Service::resource_spec>();
    }

    template<class Spec, class Configure = std::identity>
    auto crud(Configure configure = {}) -> service_api&
    {
        if (!offline_ && !api_.capsules())
            throw std::invalid_argument("Resource service requires a tenant capsule store");
        resource_builder<Spec, Service> builder{api_, service_, offline_};
        std::invoke(configure, builder);
        builder.mount();
        return *this;
    }

    using spec_type = api_route_spec;

private:
    template<class Method>
    auto capture(Method method) const
    {
        if (!method) throw std::invalid_argument("Missing service method");
        return [service = service_, method](auto&&... args)
            -> std::invoke_result_t<Method, Service&, decltype(args)...> {
            if (!service) throw std::logic_error("Cannot invoke an offline service");
            return std::invoke(method, *service, std::forward<decltype(args)>(args)...);
        };
    }
public:
    template<class Result, class Argument>
    auto post(spec_type spec, Result (Service::*method)(Argument)) -> service_api&
    {
        api_.template post_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
        return *this;
    }

    template<class Result, class Argument>
    auto put(spec_type spec, Result (Service::*method)(Argument)) -> service_api&
    {
        api_.template put_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
        return *this;
    }

    template<class Result, class Argument>
    auto patch(spec_type spec, Result (Service::*method)(Argument)) -> service_api&
    {
        api_.template patch_json<std::remove_cvref_t<Argument>>(std::move(spec), capture(method));
        return *this;
    }

    template<class Result>
    auto get(spec_type spec, Result (Service::*method)()) -> service_api&
    {
        api_.get_json(std::move(spec), capture(method));
        return *this;
    }

    template<class Result>
    auto del(spec_type spec, Result (Service::*method)()) -> service_api&
    {
        api_.del_json(std::move(spec), capture(method));
        return *this;
    }
};

} // namespace cnetboot::framework::web
