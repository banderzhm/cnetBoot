module;

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>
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
import cnetboot.framework.web.schema_reflect;

export namespace cnetboot::framework::web {

/// Compile-time ordered list of member pointers forming a field policy whitelist.
template <auto... MemberPtrs>
struct field_list
{
    static constexpr std::size_t size = sizeof...(MemberPtrs);
};

/// Ergonomic variable template: `web::fields<&entity::id, &entity::name>`.
template <auto... MemberPtrs>
inline constexpr field_list<MemberPtrs...> fields{};

/// Bitmask of standard CRUD operations for selective pruning via `.only()` / `.without()`.
enum class crud_op : std::uint8_t
{
    none   = 0,
    create = 1u << 0,
    list   = 1u << 1,
    read   = 1u << 2,
    update = 1u << 3,
    del    = 1u << 4,
    all    = create | list | read | update | del,
};

[[nodiscard]] constexpr auto operator|(crud_op a, crud_op b) noexcept -> crud_op
{
    return static_cast<crud_op>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr auto operator&(crud_op a, crud_op b) noexcept -> crud_op
{
    return static_cast<crud_op>(static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr auto operator~(crud_op a) noexcept -> crud_op
{
    return static_cast<crud_op>(~static_cast<std::uint8_t>(a));
}

[[nodiscard]] constexpr auto has_op(crud_op mask, crud_op flag) noexcept -> bool
{
    return static_cast<std::uint8_t>(mask & flag) != 0;
}

/// Sanitized pagination + whitelisted filter parameters passed to a resource_store.
struct resource_query
{
    cnetboot::framework::pagination::page_request page{};
    std::map<std::string, std::string, std::less<>> filters{};
};

/// Storage backend concept decoupling resource_engine from ORM vs. XML Mapper vs. hybrid stores.
template <typename Store, typename Entity, typename IdT>
concept resource_store = requires(Store& s, std::string_view tenant_id,
    const resource_query& query, const IdT& id, Entity entity, bool is_create)
{
    { s.list(tenant_id, query) } -> std::same_as<cnetmod::task<
        std::expected<cnetboot::framework::pagination::page_result<Entity>,
            cnetboot::framework::error::error_code>>>;
    { s.find(tenant_id, id) } -> std::same_as<cnetmod::task<
        std::expected<std::optional<Entity>,
            cnetboot::framework::error::error_code>>>;
    { s.save(std::move(entity), is_create) } -> std::same_as<cnetmod::task<
        std::expected<Entity, cnetboot::framework::error::error_code>>>;
    { s.remove(tenant_id, id) } -> std::same_as<cnetmod::task<
        std::expected<bool, cnetboot::framework::error::error_code>>>;
};

namespace detail {

template <typename MemberPtr>
struct member_pointer_traits;

template <typename ClassT, typename ValueT>
struct member_pointer_traits<ValueT ClassT::*>
{
    using class_type = ClassT;
    using value_type = ValueT;
};

template <auto MemberPtr>
using member_value_t = typename member_pointer_traits<decltype(MemberPtr)>::value_type;

template <auto A, auto B>
consteval auto same_member_ptr() noexcept -> bool
{
    if constexpr (std::same_as<decltype(A), decltype(B)>)
        return A == B;
    else
        return false;
}

template <typename FieldList, auto TargetPtr>
struct contains_field : std::false_type {};

template <auto... Ptrs, auto TargetPtr>
struct contains_field<field_list<Ptrs...>, TargetPtr>
    : std::bool_constant<(same_member_ptr<Ptrs, TargetPtr>() || ...)> {};

template <typename FieldList, auto TargetPtr>
inline constexpr bool contains_field_v =
    contains_field<std::remove_cvref_t<FieldList>, TargetPtr>::value;

/// Maps any compile-time member pointer on an aggregate Entity to its exact C++ field name via PFR.
template <typename Entity, auto MemberPtr>
[[nodiscard]] auto field_name_of() -> std::string_view
{
    static const Entity prototype{};
    const void* target = static_cast<const void*>(&(prototype.*MemberPtr));
    std::string_view matched;
    [&]<std::size_t... Is>(std::index_sequence<Is...>)
    {
        (([&]
        {
            const void* current = static_cast<const void*>(&boost::pfr::get<Is>(prototype));
            if (current == target)
                matched = boost::pfr::get_name<Is, Entity>();
        }()), ...);
    }(std::make_index_sequence<boost::pfr::tuple_size_v<Entity>>{});
    return matched;
}

template <typename FieldT>
[[nodiscard]] auto field_to_document(const FieldT& value) -> cnetmod::json::document
{
    using Clean = std::remove_cvref_t<FieldT>;
    if constexpr (is_optional_v<Clean>)
    {
        if (!value.has_value())
            return cnetmod::json::document(nullptr);
        return field_to_document(*value);
    }
    else
    {
        return cnetmod::json::document(value);
    }
}

template <typename FieldT>
[[nodiscard]] auto assign_field_from_document(FieldT& target,
    const cnetmod::json::document& node) -> bool
{
    using Clean = std::remove_cvref_t<FieldT>;
    if constexpr (is_optional_v<Clean>)
    {
        if (node.is_null())
        {
            target.reset();
            return true;
        }
        using Inner = typename unwrap_optional<Clean>::type;
        auto parsed = cnetmod::json::from_document<Inner>(node);
        if (!parsed)
            return false;
        target = std::move(*parsed);
        return true;
    }
    else
    {
        auto parsed = cnetmod::json::from_document<Clean>(node);
        if (!parsed)
            return false;
        target = std::move(*parsed);
        return true;
    }
}

template <typename Entity, auto... Ptrs>
[[nodiscard]] auto project_fields(const Entity& row, field_list<Ptrs...>)
    -> cnetmod::json::document
{
    auto obj = cnetmod::json::object();
    ((obj[std::string{field_name_of<Entity, Ptrs>()}] =
          field_to_document(row.*Ptrs)), ...);
    return obj;
}

template <typename Entity, auto... Ptrs>
[[nodiscard]] auto apply_writable_fields(Entity& row,
    const cnetmod::json::document& body, field_list<Ptrs...>) -> bool
{
    if (!body.is_object())
        return false;
    bool ok = true;
    (([&]
    {
        if (!ok)
            return;
        const std::string key{field_name_of<Entity, Ptrs>()};
        if (body.contains(key))
            ok = assign_field_from_document(row.*Ptrs, body[key]);
    }()), ...);
    return ok;
}

template <typename Entity, auto... Ptrs>
[[nodiscard]] auto extract_whitelisted_filters(std::string_view raw_query,
    field_list<Ptrs...>) -> std::map<std::string, std::string, std::less<>>
{
    std::map<std::string, std::string, std::less<>> out;
    (([&]
    {
        const auto name = field_name_of<Entity, Ptrs>();
        if (const auto val = query::value(raw_query, name); val && !val->empty())
            out.emplace(std::string{name}, *val);
    }()), ...);
    return out;
}

template <typename Entity, auto... Ptrs>
[[nodiscard]] auto schema_for_fields(field_list<Ptrs...>, bool all_optional = false)
    -> cnetmod::json::document
{
    auto properties = cnetmod::json::object();
    auto required = cnetmod::json::array();
    (([&]
    {
        using FieldT = std::remove_cvref_t<member_value_t<Ptrs>>;
        const std::string name{field_name_of<Entity, Ptrs>()};
        properties[name] = json_schema_for<FieldT>();
        if (!all_optional && !is_optional_v<FieldT>)
            required.get_array().emplace_back(name);
    }()), ...);

    auto schema = cnetmod::json::object({
        {"type", "object"},
        {"properties", std::move(properties)},
    });
    if (!required.get_array().empty())
        schema["required"] = std::move(required);
    return schema;
}

template <typename Entity, auto... Ptrs>
[[nodiscard]] auto query_params_for_fields(field_list<Ptrs...>)
    -> std::vector<openapi_parameter>
{
    std::vector<openapi_parameter> params{
        {.name = "page", .in = "query", .schema_type = "integer", .required = false},
        {.name = "pageSize", .in = "query", .schema_type = "integer", .required = false},
    };
    (([&]
    {
        using FieldT = std::remove_cvref_t<member_value_t<Ptrs>>;
        std::string stype = "string";
        if constexpr (std::same_as<FieldT, bool>)
            stype = "boolean";
        else if constexpr (std::integral<FieldT>)
            stype = "integer";
        else if constexpr (std::floating_point<FieldT>)
            stype = "number";
        params.push_back({
            .name = std::string{field_name_of<Entity, Ptrs>()},
            .in = "query",
            .schema_type = std::move(stype),
            .required = false,
        });
    }()), ...);
    return params;
}

template <typename IdT>
[[nodiscard]] auto parse_resource_id(std::string_view raw) -> std::optional<IdT>
{
    using Clean = std::remove_cvref_t<IdT>;
    if constexpr (std::same_as<Clean, std::string>)
    {
        if (raw.empty())
            return std::nullopt;
        return std::string{raw};
    }
    else if constexpr (std::integral<Clean>)
    {
        Clean value{};
        const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
        if (ec != std::errc{} || ptr != raw.data() + raw.size() || value <= 0)
            return std::nullopt;
        return value;
    }
    else
    {
        return std::nullopt;
    }
}

template <typename MethodFn>
void register_by_method(cnetmod::http::router& routes, std::string_view method,
    std::string_view path, MethodFn&& fn, cnetmod::http::endpoint_metadata meta)
{
    if (method == "GET")
        routes.get(path, std::forward<MethodFn>(fn), std::move(meta));
    else if (method == "POST")
        routes.post(path, std::forward<MethodFn>(fn), std::move(meta));
    else if (method == "PATCH")
        routes.patch(path, std::forward<MethodFn>(fn), std::move(meta));
    else if (method == "PUT")
        routes.put(path, std::forward<MethodFn>(fn), std::move(meta));
    else if (method == "DELETE")
        routes.del(path, std::forward<MethodFn>(fn), std::move(meta));
    else
        throw std::invalid_argument{std::format("unsupported HTTP method: {}", method)};
}

} // namespace detail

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

    resource_builder(api_router& api, std::shared_ptr<Store> store)
        : api_{&api},
          store_{std::move(store)}
    {
        if (!store_)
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

    /// Replaces the default GET list handler (e.g. delegating to a custom XML Mapper query).
    auto override_list(custom_op_fn fn) -> resource_builder&
    {
        list_override_ = std::move(fn);
        return *this;
    }

    /// Replaces the default POST create handler.
    auto override_create(custom_op_fn fn) -> resource_builder&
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

        const auto full_path = std::format("{}{}", Spec::base_path, suffix);
        const auto perm = make_perm(action_perm);
        if (summary.empty())
            summary = std::format("{} {}", method, full_path);

        pending_custom_.push_back([this, method = std::move(method),
                                   full_path = std::move(full_path),
                                   perm = std::move(perm),
                                   action_perm = std::move(action_perm),
                                   summary = std::move(summary),
                                   fn = std::forward<Handler>(handler)]() mutable
        {
            if (auto& oa = api_->openapi())
            {
                openapi_operation op{
                    .method = method,
                    .path = api_router::format_openapi_path(full_path),
                    .summary = summary,
                    .operation_id = std::format("{}_{}", Spec::tag, action_perm),
                    .tags = {std::string{Spec::tag}},
                    .permission = perm,
                    .requires_auth = true,
                    .success_status = 200,
                    .request_schema = json_schema_for<ReqDto>(),
                };
                if constexpr (!std::same_as<RespT, void> &&
                    !std::same_as<std::remove_cvref_t<RespT>, cnetmod::json::document>)
                    op.response_schema = json_schema_for<RespT>();
                oa->add_operation(std::move(op));
            }

            auto capsules = api_->capsules();
            auto store = store_;
            api_route_spec spec{.path = full_path, .permission = perm};
            detail::register_by_method(
                api_->raw_router(), method, full_path,
                [capsules = std::move(capsules), store = std::move(store),
                 fn = std::move(fn)](cnetmod::http::request_context& req)
                    -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope)
                    {
                        respond_error(req, scope.error());
                        co_return;
                    }
                    const auto id = detail::parse_resource_id<id_type>(req.param("id"));
                    if (!id)
                    {
                        respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                        co_return;
                    }
                    const auto found = co_await store->find(scope->tenant_id(), *id);
                    if (!found)
                    {
                        respond_error(req, found.error());
                        co_return;
                    }
                    if (!found->has_value())
                    {
                        respond_error(req, cnetboot::framework::error::error_code::request_not_found);
                        co_return;
                    }
                    if (const auto err = check_hierarchy_access(req, **found, true))
                    {
                        respond_error(req, *err);
                        co_return;
                    }
                    const auto body = decode_request_body<ReqDto>(
                        co_await req.read_full_body());
                    if (!body)
                    {
                        respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                        co_return;
                    }
                    api_router::respond_expected(req, co_await fn(*scope, **found, *body));
                },
                api_router::make_metadata(spec));
        });
        return *this;
    }

    /**
     * @brief Registers a tenant-isolated collection-level custom action (e.g. GET /stats
     *        backed by a custom XML Mapper aggregation).
     */
    template <typename Handler>
    auto collection_action(std::string method, std::string suffix,
        std::string action_perm, Handler&& handler,
        std::string summary = {}) -> resource_builder&
    {
        using RespT = detail::task_expected_value_t<std::invoke_result_t<
            Handler&, const cnetboot::framework::saas::tenant_scope&,
            cnetmod::http::request_context&>>;

        const auto full_path = std::format("{}{}", Spec::base_path, suffix);
        const auto perm = make_perm(action_perm);
        if (summary.empty())
            summary = std::format("{} {}", method, full_path);

        pending_custom_.push_back([this, method = std::move(method),
                                   full_path = std::move(full_path),
                                   perm = std::move(perm),
                                   action_perm = std::move(action_perm),
                                   summary = std::move(summary),
                                   fn = std::forward<Handler>(handler)]() mutable
        {
            if (auto& oa = api_->openapi())
            {
                openapi_operation op{
                    .method = method,
                    .path = api_router::format_openapi_path(full_path),
                    .summary = summary,
                    .operation_id = std::format("{}_{}", Spec::tag, action_perm),
                    .tags = {std::string{Spec::tag}},
                    .permission = perm,
                    .requires_auth = true,
                    .success_status = 200,
                };
                if constexpr (!std::same_as<RespT, void> &&
                    !std::same_as<std::remove_cvref_t<RespT>, cnetmod::json::document>)
                    op.response_schema = json_schema_for<RespT>();
                oa->add_operation(std::move(op));
            }

            auto capsules = api_->capsules();
            api_route_spec spec{.path = full_path, .permission = perm};
            detail::register_by_method(
                api_->raw_router(), method, full_path,
                [capsules = std::move(capsules),
                 fn = std::move(fn)](cnetmod::http::request_context& req)
                    -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope)
                    {
                        respond_error(req, scope.error());
                        co_return;
                    }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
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
            return cnetboot::framework::error::error_code::request_not_found;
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

    void record_crud_openapi(std::string_view method, std::string_view path,
        std::string_view action, std::string summary,
        std::optional<cnetmod::json::document> req_schema,
        std::optional<cnetmod::json::document> resp_schema,
        std::vector<openapi_parameter> params = {}) const
    {
        if (!api_->openapi())
            return;
        api_->openapi()->add_operation({
            .method = std::string{method},
            .path = api_router::format_openapi_path(path),
            .summary = std::move(summary),
            .operation_id = std::format("{}_{}", Spec::tag, action),
            .tags = {std::string{Spec::tag}},
            .parameters = std::move(params),
            .permission = make_perm(action),
            .requires_auth = true,
            .success_status = 200,
            .request_schema = std::move(req_schema),
            .response_schema = std::move(resp_schema),
        });
    }

    void mount_create(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        const auto perm = make_perm("create");
        record_crud_openapi("POST", path, "create",
            std::format("Create {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, false),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        api_route_spec spec{.path = path, .permission = perm};
        if (create_override_)
        {
            api_->raw_router().post(
                path,
                [capsules, fn = std::move(create_override_)](
                    cnetmod::http::request_context& req) -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) { respond_error(req, scope.error()); co_return; }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
            return;
        }

        auto store = store_;
        api_->raw_router().post(
            path,
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) { respond_error(req, scope.error()); co_return; }

                const auto parsed = cnetmod::json::parse_document(
                    co_await req.read_full_body());
                if (!parsed)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }

                entity_type entity{};
                if (!detail::apply_writable_fields(entity, *parsed, Spec::writable))
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                // Enforce tenant & hierarchy RLS unconditionally on create.
                stamp_hierarchy_fields(entity, req, *scope);

                const auto saved = co_await store->save(std::move(entity), true);
                if (!saved) { respond_error(req, saved.error()); co_return; }
                api_router::respond_expected(req,
                    api_result{detail::project_fields(*saved, Spec::readable)});
            },
            api_router::make_metadata(spec));
    }

    void mount_list(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        const auto perm = make_perm("list");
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
        record_crud_openapi("GET", path, "list",
            std::format("List {}", Spec::tag),
            std::nullopt, std::move(page_schema),
            detail::query_params_for_fields<entity_type>(Spec::filterable));

        api_route_spec spec{.path = path, .permission = perm};
        if (list_override_)
        {
            api_->raw_router().get(
                path,
                [capsules, fn = std::move(list_override_)](
                    cnetmod::http::request_context& req) -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) { respond_error(req, scope.error()); co_return; }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
            return;
        }

        auto store = store_;
        api_->raw_router().get(
            path,
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) { respond_error(req, scope.error()); co_return; }

                const auto raw = req.query_string();
                resource_query q{
                    .page = cnetboot::framework::pagination::normalize({
                        .page = query::integer(raw, "page").value_or(1),
                        .page_size = query::integer(raw, "pageSize")
                                         .value_or(cnetboot::framework::pagination::default_page_size),
                    }),
                    .filters = detail::extract_whitelisted_filters<entity_type>(
                        raw, Spec::filterable),
                };

                const auto page = co_await store->list(scope->tenant_id(), q);
                if (!page) { respond_error(req, page.error()); co_return; }

                auto items = cnetmod::json::array();
                items.get_array().reserve(page->items.size());
                for (const auto& row : page->items)
                    items.get_array().push_back(detail::project_fields(row, Spec::readable));

                api_router::respond_expected(req, api_result{cnetmod::json::object({
                    {"items", std::move(items)},
                    {"total", page->total},
                    {"page", page->page},
                    {"pageSize", page->page_size},
                })});
            },
            api_router::make_metadata(spec));
    }

    void mount_read(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        const auto perm = make_perm("read");
        record_crud_openapi("GET", path, "read",
            std::format("Get {} by ID", Spec::tag),
            std::nullopt,
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        api_route_spec spec{.path = path, .permission = perm};
        if (read_override_)
        {
            api_->raw_router().get(
                path,
                [capsules, fn = std::move(read_override_)](
                    cnetmod::http::request_context& req) -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) { respond_error(req, scope.error()); co_return; }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
            return;
        }

        auto store = store_;
        api_->raw_router().get(
            path,
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) { respond_error(req, scope.error()); co_return; }

                const auto id = detail::parse_resource_id<id_type>(req.param("id"));
                if (!id)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                const auto found = co_await store->find(scope->tenant_id(), *id);
                if (!found) { respond_error(req, found.error()); co_return; }
                if (!found->has_value())
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_not_found);
                    co_return;
                }
                if (const auto err = check_hierarchy_access(req, **found, false))
                {
                    respond_error(req, *err);
                    co_return;
                }
                api_router::respond_expected(req,
                    api_result{detail::project_fields(**found, Spec::readable)});
            },
            api_router::make_metadata(spec));
    }

    void mount_update(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        const auto perm = make_perm("update");
        record_crud_openapi("PATCH", path, "update",
            std::format("Update {}", Spec::tag),
            detail::schema_for_fields<entity_type>(Spec::writable, true),
            detail::schema_for_fields<entity_type>(Spec::readable, false));

        api_route_spec spec{.path = path, .permission = perm};
        if (update_override_)
        {
            api_->raw_router().patch(
                path,
                [capsules, fn = std::move(update_override_)](
                    cnetmod::http::request_context& req) -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) { respond_error(req, scope.error()); co_return; }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
            return;
        }

        auto store = store_;
        api_->raw_router().patch(
            path,
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) { respond_error(req, scope.error()); co_return; }

                const auto id = detail::parse_resource_id<id_type>(req.param("id"));
                if (!id)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                const auto found = co_await store->find(scope->tenant_id(), *id);
                if (!found) { respond_error(req, found.error()); co_return; }
                if (!found->has_value())
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_not_found);
                    co_return;
                }
                if (const auto err = check_hierarchy_access(req, **found, true))
                {
                    respond_error(req, *err);
                    co_return;
                }
                const auto parsed = cnetmod::json::parse_document(
                    co_await req.read_full_body());
                if (!parsed)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }

                entity_type updated = **found;
                if (!detail::apply_writable_fields(updated, *parsed, Spec::writable))
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                // Re-assert tenant RLS invariants after patch.
                using TenantT = std::remove_cvref_t<detail::member_value_t<Spec::tenant_field>>;
                if constexpr (std::same_as<TenantT, std::string>)
                    updated.*Spec::tenant_field = std::string{scope->tenant_id()};
                else
                    updated.*Spec::tenant_field = (**found).*Spec::tenant_field;

                const auto saved = co_await store->save(std::move(updated), false);
                if (!saved) { respond_error(req, saved.error()); co_return; }
                api_router::respond_expected(req,
                    api_result{detail::project_fields(*saved, Spec::readable)});
            },
            api_router::make_metadata(spec));
    }

    void mount_delete(const std::string& path,
        const std::shared_ptr<cnetboot::framework::saas::tenant_capsule_store>& capsules)
    {
        const auto perm = make_perm("delete");
        record_crud_openapi("DELETE", path, "delete",
            std::format("Delete {}", Spec::tag),
            std::nullopt,
            cnetmod::json::object({
                {"type", "object"},
                {"properties", cnetmod::json::object({
                    {"success", cnetmod::json::object({{"type", "boolean"}})},
                })},
            }));

        api_route_spec spec{.path = path, .permission = perm};
        if (delete_override_)
        {
            api_->raw_router().del(
                path,
                [capsules, fn = std::move(delete_override_)](
                    cnetmod::http::request_context& req) -> cnetmod::task<void>
                {
                    const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                    if (!scope) { respond_error(req, scope.error()); co_return; }
                    api_router::respond_expected(req, co_await fn(*scope, req));
                },
                api_router::make_metadata(spec));
            return;
        }

        auto store = store_;
        api_->raw_router().del(
            path,
            [capsules, store = std::move(store)](
                cnetmod::http::request_context& req) -> cnetmod::task<void>
            {
                const auto scope = api_router::resolve_tenant_scope(req, capsules.get());
                if (!scope) { respond_error(req, scope.error()); co_return; }

                const auto id = detail::parse_resource_id<id_type>(req.param("id"));
                if (!id)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_invalid_argument);
                    co_return;
                }
                if (req.scope().find<cnetboot::framework::saas::hierarchy_scope>() != nullptr)
                {
                    const auto existing = co_await store->find(scope->tenant_id(), *id);
                    if (!existing) { respond_error(req, existing.error()); co_return; }
                    if (!existing->has_value())
                    {
                        respond_error(req, cnetboot::framework::error::error_code::request_not_found);
                        co_return;
                    }
                    if (const auto err = check_hierarchy_access(req, **existing, true))
                    {
                        respond_error(req, *err);
                        co_return;
                    }
                }
                const auto removed = co_await store->remove(scope->tenant_id(), *id);
                if (!removed) { respond_error(req, removed.error()); co_return; }
                if (!*removed)
                {
                    respond_error(req, cnetboot::framework::error::error_code::request_not_found);
                    co_return;
                }
                api_router::respond_expected(req, typed_api_result<void>{});
            },
            api_router::make_metadata(spec));
    }

    api_router* api_;
    std::shared_ptr<Store> store_;
    crud_op enabled_ops_{crud_op::all};
    custom_op_fn list_override_;
    custom_op_fn create_override_;
    custom_op_fn read_override_;
    custom_op_fn update_override_;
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

} // namespace cnetboot::framework::web
