module;

#include <cnetmod/json_codec.hpp>

export module cnetboot.framework.web.resource_crud;
import cnetboot.framework.web.resource_routes;

import cnetboot.framework.web.resource_firewall;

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
export namespace cnetboot::framework::web::detail {

struct resource_crud_options
{
    using custom_op_fn = std::function<cnetmod::task<api_result>(
        const cnetboot::framework::saas::tenant_scope&,
        cnetmod::http::request_context&)>;

    using mutation_op_fn = std::function<cnetmod::task<api_result>(
        const cnetboot::framework::saas::tenant_scope&,
        cnetmod::http::request_context&,
        const cnetmod::json::document&)>;

    crud_op enabled_ops{crud_op::all};
    cnetboot::framework::pagination::page_bounds page_bounds{};
    bool strict_pagination{false};
    custom_op_fn list_override;
    mutation_op_fn create_override;
    custom_op_fn read_override;
    mutation_op_fn update_override;
    custom_op_fn delete_override;
};

/// Mounts the standard routes after the builder registers custom actions.
template <class Spec, class Store>
class resource_crud
{
    api_router& api_;
    std::shared_ptr<Store> store_;
    resource_crud_options options_;
    using entity_type = typename Spec::entity;
    using id_type = std::remove_cvref_t<detail::member_value_t<Spec::id_field>>;

public:
    resource_crud(api_router& api, std::shared_ptr<Store> store, resource_crud_options options)
        : api_{api},
          store_{std::move(store)},
          options_{std::move(options)}
    {}

    void mount()
    {
        const std::string base{Spec::base_path};
        const std::string item_path = std::format("{}/:id", base);
        auto capsules = api_.capsules();

        if (has_op(options_.enabled_ops, crud_op::create))
        {
            if constexpr (requires(Store& store, entity_type row) { store.save(std::move(row), true); })
                mount_create(base, capsules);
            else
                throw std::invalid_argument("Resource needs save() or an explicit create route");
        }
        if (has_op(options_.enabled_ops, crud_op::list))
            mount_list(base, capsules);
        if (has_op(options_.enabled_ops, crud_op::read))
            mount_read(item_path, capsules);
        if (has_op(options_.enabled_ops, crud_op::update))
            mount_update(item_path, capsules);
        if (has_op(options_.enabled_ops, crud_op::del))
            mount_delete(item_path, capsules);
    }

private:
    using routes = detail::resource_routes<Spec>;
    using error_code = cnetboot::framework::error::error_code;
    using empty = wire::empty_request;
    using mutation = detail::resource_message<Spec, true>;
    using projection = detail::resource_message<Spec, false>;
    using document = cnetmod::json::document;

    template <class Body, class Input = wire::message<Body>, class Fn>
    void bind_override(std::string_view method, api_route_spec spec, Fn fn)
    {
        api_.bind_unary<Body, Input>(
            method,
            std::move(spec),
            [capsules = api_.capsules(), fn = std::move(fn)](
                cnetmod::http::request_context& req,
                const Body& body) -> cnetmod::task<api_result> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};
                if constexpr (std::same_as<Body, document>)
                    co_return co_await fn(*scope, req, body);
                else
                    co_return co_await fn(*scope, req);
            });
    }

    void mount_create(
        const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = routes::crud_spec(
            path,
            "create",
            std::format("Create {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, false),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (options_.create_override)
        {
            bind_override<document, mutation>("POST", std::move(spec), std::move(options_.create_override));
            return;
        }

        auto store = store_;
        api_.bind_unary<document, mutation, projection>(
            "POST",
            std::move(spec),
            [capsules, store = std::move(store)](cnetmod::http::request_context& req, const document& body)
                -> cnetmod::task<api_result> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};

                entity_type entity{};
                if (!detail::apply_writable_fields(entity, body, Spec::writable))
                    co_return std::unexpected{error_code::request_invalid_argument};
                // Enforce tenant & hierarchy RLS unconditionally on create.
                detail::resource_access<Spec>::stamp_hierarchy_fields(entity, req, *scope);

                const auto saved = co_await store->save(std::move(entity), true);
                if (!saved)
                    co_return std::unexpected{saved.error()};
                co_return detail::project_fields(*saved, Spec::readable);
            });
    }

    void mount_list(
        const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto page_schema = cnetmod::json::object({
            {"type", "object"},
            {"properties",
                cnetmod::json::object({
                    {"items",
                        cnetmod::json::object({
                            {"type", "array"},
                            {"items", detail::schema_for_fields<entity_type>(Spec::readable, false)},
                        })},
                    {"total", cnetmod::json::object({{"type", "integer"}})},
                    {"page", cnetmod::json::object({{"type", "integer"}})},
                    {"pageSize", cnetmod::json::object({{"type", "integer"}})},
                })},
        });
        auto spec = routes::crud_spec(
            path,
            "list",
            std::format("List {}", Spec::tag),
            std::nullopt,
            std::move(page_schema),
            detail::query_params_for_fields<entity_type>(Spec::filterable));

        if (options_.list_override)
        {
            bind_override<empty>("GET", std::move(spec), std::move(options_.list_override));
            return;
        }

        auto store = store_;
        const auto bounds = options_.page_bounds;
        const bool strict = options_.strict_pagination;
        api_.bind_unary<empty, wire::message<empty>, detail::resource_page<Spec>>(
            "GET",
            std::move(spec),
            [capsules, store = std::move(store), bounds, strict](
                cnetmod::http::request_context& req,
                const wire::empty_request&) -> cnetmod::task<api_result> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};

                const auto raw = route_query(req);
                cnetboot::framework::pagination::page_request parsed_page{};
                if (strict)
                {
                    const auto checked = query::strict_page(raw, bounds);
                    if (!checked)
                        co_return std::unexpected{checked.error()};
                    parsed_page = *checked;
                }
                else
                {
                    parsed_page = query::page(raw, bounds);
                }

                cnetboot::framework::pagination::resource_query q{
                    .page = parsed_page,
                    .filters = detail::extract_whitelisted_filters<entity_type>(raw, Spec::filterable),
                };

                const auto page = co_await store->list(scope->tenant_id(), q);
                if (!page)
                    co_return std::unexpected{page.error()};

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

    void mount_read(
        const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = routes::crud_spec(
            path,
            "read",
            std::format("Get {} by ID", Spec::tag),
            std::nullopt,
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (options_.read_override)
        {
            bind_override<empty>("GET", std::move(spec), std::move(options_.read_override));
            return;
        }

        auto store = store_;
        api_.bind_unary<empty, wire::message<empty>, projection>(
            "GET",
            std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req,
                const wire::empty_request&) -> cnetmod::task<api_result> {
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
                        detail::resource_access<Spec>::check_hierarchy_access(req, **found, false))
                    co_return std::unexpected{*err};
                co_return detail::project_fields(**found, Spec::readable);
            });
    }

    void mount_update(
        const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = routes::crud_spec(
            path,
            "update",
            std::format("Update {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, true),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        if (options_.update_override)
        {
            bind_override<document, mutation>(
                "PATCH",
                std::move(spec),
                std::move(options_.update_override));
            return;
        }

        auto store = store_;
        api_.bind_unary<document, mutation, projection>(
            "PATCH",
            std::move(spec),
            [capsules, store = std::move(store)](cnetmod::http::request_context& req, const document& body)
                -> cnetmod::task<api_result> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};

                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                auto merge = [&req, &body](entity_type& row) -> std::optional<error_code> {
                    if (auto err = detail::resource_access<Spec>::check_hierarchy_access(req, row, true))
                        return err;
                    if (!detail::apply_writable_fields(row, body, Spec::writable))
                        return error_code::request_invalid_argument;
                    return std::nullopt;
                };
                auto present = [&body]<auto P>() {
                    static_assert(detail::contains_field_v<decltype(Spec::writable), P>);
                    return body.contains(std::string{detail::field_name_of<entity_type, P>()});
                };
                const auto tenant = scope->tenant_id();
                auto update = [&]() -> cnetmod::task<typed_api_result<entity_type>> {
                    if constexpr (requires { store->patch(tenant, *id, merge, present); })
                        co_return co_await store->patch(tenant, *id, merge, present);
                    else
                    {
                        auto found = co_await store->find(tenant, *id);
                        if (!found)
                            co_return std::unexpected{found.error()};
                        if (!*found)
                            co_return std::unexpected{error_code::request_not_found};
                        if (auto err = merge(**found))
                            co_return std::unexpected{*err};
                        co_return co_await store->save(std::move(**found), false);
                    }
                };
                const auto saved = co_await update();
                if (!saved)
                    co_return std::unexpected{saved.error()};
                co_return detail::project_fields(*saved, Spec::readable);
            });
    }

    void mount_delete(
        const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        auto spec = routes::crud_spec(
            path,
            "delete",
            std::format("Delete {}", Spec::tag),
            std::nullopt,
            cnetmod::json::object({
                {"type", "object"},
                {"properties",
                    cnetmod::json::object({
                        {"success", cnetmod::json::object({{"type", "boolean"}})},
                    })},
            }));

        if (options_.delete_override)
        {
            bind_override<empty>("DELETE", std::move(spec), std::move(options_.delete_override));
            return;
        }

        auto store = store_;
        api_.bind_unary<empty, wire::message<empty>, void>(
            "DELETE",
            std::move(spec),
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req,
                const wire::empty_request&) -> cnetmod::task<typed_api_result<void>> {
                const auto scope = api_router::extract_scope(req, capsules.get());
                if (!scope)
                    co_return std::unexpected{scope.error()};

                const auto id = detail::parse_resource_id<id_type>(route_parameter(req, "id"));
                if (!id)
                    co_return std::unexpected{error_code::request_invalid_argument};
                if (req.scope().find<cnetboot::framework::saas::hierarchy_scope>() != nullptr)
                {
                    const auto existing = co_await store->find(scope->tenant_id(), *id);
                    if (!existing)
                        co_return std::unexpected{existing.error()};
                    if (!existing->has_value())
                        co_return std::unexpected{error_code::request_not_found};
                    if (const auto err =
                            detail::resource_access<Spec>::check_hierarchy_access(req, **existing, true))
                        co_return std::unexpected{*err};
                }
                const auto removed = co_await store->remove(scope->tenant_id(), *id);
                if (!removed)
                    co_return std::unexpected{removed.error()};
                if (!*removed)
                    co_return std::unexpected{error_code::request_not_found};
                co_return typed_api_result<void>{};
            });
    }
};

} // namespace cnetboot::framework::web::detail
