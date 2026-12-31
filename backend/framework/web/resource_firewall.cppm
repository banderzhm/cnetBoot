module;

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>
#include <cnetmod/json_codec.hpp>

/**
 * @brief Compile-time field policy whitelists, resource_store concept, and
 *        Boost.PFR field-level mass-assignment / redaction firewall.
 */
export module cnetboot.framework.web.resource_firewall;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.pagination;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.query;
import cnetboot.framework.web.wire;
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


template<class Spec>
constexpr auto resource_name() -> std::string_view
{
    if constexpr (requires { Spec::resource_name; }) return Spec::resource_name;
    else return Spec::tag;
}

// Derive the binary contract from the same allowlists as JSON and OpenAPI.
// Every write field has presence, so PATCH can distinguish false/zero from omission.
template<class Spec, bool Write>
struct resource_message
{
    using entity = typename Spec::entity;

    // Keep a collection as one JSON value so an explicit empty array survives PATCH.
    template<class T>
    using value_type = std::conditional_t<wire::codec::traits<T>::repeated,
        cnetmod::json::document, wire::codec::base<T>>;

    static auto name() -> std::string
    {
        return wire::identifier(resource_name<Spec>()) + (Write ? "Mutation" : "Resource");
    }

    template<class Fn>
    static void visit(Fn fn)
    {
        auto apply = [&]<auto... P>(field_list<P...>) {
            (fn.template operator()<P>(), ...);
        };
        if constexpr (Write) apply(Spec::writable);
        else apply(Spec::readable);
    }

    static auto fields() -> const std::vector<wire::field>&
    {
        static const auto layout = [] {
            std::vector<wire::field> out;
            visit([&]<auto P> {
                using V = value_type<member_value_t<P>>;
                out.push_back({0, std::string(field_name_of<entity, P>()),
                    "optional " + wire::codec::name<V>()});
            });
            if constexpr (Write)
            {
                // The combined update request also owns the path ID. Reserve its
                // published number when new writable fields are added.
                auto combined = wire::identifier(resource_name<Spec>()) + "UpdateRequest";
                if (wire::history().contains("message " + combined + " {"))
                    out = wire::resolve(combined, std::move(out), wire::history());
            }
            return wire::resolve(name(), std::move(out), wire::history());
        }();
        return layout;
    }

    static auto declare(std::map<std::string, std::string>& catalog) -> std::string
    {
        catalog.emplace(name(), wire::definition(name(), fields()));
        visit([&]<auto P> {
            using V = value_type<member_value_t<P>>;
            if constexpr (wire::codec::nested<V>) wire::message<V>::declare(catalog);
        });
        return name();
    }

    static auto parse(std::string_view bytes) -> std::optional<cnetmod::json::document>
    {
        auto result = cnetmod::json::object();
        auto data = wire::decode(fields(), bytes);
        if (!data) return std::nullopt;
        std::size_t i = 0;
        bool valid = true;
        visit([&]<auto P> {
            const auto& field = fields()[i++];
            auto [first, end] = data->equal_range(field.number);
            if (first == end) return;
            using V = value_type<member_value_t<P>>;
            auto value = wire::codec::read<V>(std::prev(end)->second, 0);
            if (!value) valid = false;
            else result[field.name] = field_to_document(*value);
        });
        if (!valid) return std::nullopt;
        return result;
    }

    static auto serialize(const cnetmod::json::document& doc) -> std::string
    {
        wire::values data;
        std::size_t i = 0;
        visit([&]<auto P> {
            const auto& field = fields()[i++];
            if (!doc.contains(field.name) || doc[field.name].is_null()) return;
            using V = value_type<member_value_t<P>>;
            auto value = cnetmod::json::from_document<V>(doc[field.name]);
            if (!value) throw std::logic_error("Invalid resource field " + field.name);
            data.emplace(field.number, wire::codec::write(*value, 0));
        });
        return wire::encode(data);
    }
};

template<class Spec>
struct resource_page
{
    using row = resource_message<Spec, false>;
    static auto declare(std::map<std::string, std::string>& catalog) -> std::string
    {
        auto name = row::declare(catalog) + "Page";
        const std::vector<wire::field> layout{
            {1, "items", "repeated " + row::name()}, {2, "total", "int64"},
            {3, "page", "int64"}, {4, "pageSize", "int64"}};
        catalog.emplace(name, wire::definition(name, layout));
        return name;
    }

    static auto serialize(const cnetmod::json::document& doc) -> std::string
    {
        wire::values data;
        for (const auto& item : doc["items"].get_array())
            data.emplace(1, row::serialize(item));
        data.emplace(2, doc["total"].get<std::uint64_t>());
        data.emplace(3, doc["page"].get<std::uint64_t>());
        data.emplace(4, doc["pageSize"].get<std::uint64_t>());
        return wire::encode(data);
    }
};

} // namespace detail

} // namespace cnetboot::framework::web
