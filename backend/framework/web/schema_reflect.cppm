module;

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>

/**
 * @brief Compile-time OpenAPI 3.1 JSON Schema reflection for C++23 aggregate DTOs.
 */
export module cnetboot.framework.web.schema_reflect;

import std;
import cnetmod.json;

export namespace cnetboot::framework::web {

namespace detail {

template <typename T>
struct is_optional : std::false_type {};

template <typename U>
struct is_optional<std::optional<U>> : std::true_type {};

template <typename T>
inline constexpr bool is_optional_v = is_optional<std::remove_cvref_t<T>>::value;

template <typename T>
struct is_vector : std::false_type {};

template <typename U, typename Alloc>
struct is_vector<std::vector<U, Alloc>> : std::true_type {};

template <typename T>
inline constexpr bool is_vector_v = is_vector<std::remove_cvref_t<T>>::value;

template <typename T>
struct unwrap_optional { using type = T; };

template <typename U>
struct unwrap_optional<std::optional<U>> { using type = U; };

template <typename T>
struct unwrap_vector { using type = T; };

template <typename U, typename Alloc>
struct unwrap_vector<std::vector<U, Alloc>> { using type = U; };

} // namespace detail

/// Generates an OpenAPI 3.1 JSON Schema document for type T at compile time.
/// Caps recursion depth to safely handle self-referential tree DTOs (e.g. menu_dto::children).
template <typename T>
[[nodiscard]] auto json_schema_for(int depth = 0) -> cnetmod::json::document
{
    constexpr int max_schema_depth = 6;
    using Clean = std::remove_cvref_t<T>;

    if (depth >= max_schema_depth)
        return cnetmod::json::object({{"type", "object"}});

    if constexpr (detail::is_optional_v<Clean>)
    {
        return json_schema_for<typename detail::unwrap_optional<Clean>::type>(depth);
    }
    else if constexpr (std::same_as<Clean, bool>)
    {
        return cnetmod::json::object({{"type", "boolean"}});
    }
    else if constexpr (std::integral<Clean>)
    {
        return cnetmod::json::object({{"type", "integer"}});
    }
    else if constexpr (std::floating_point<Clean>)
    {
        return cnetmod::json::object({{"type", "number"}});
    }
    else if constexpr (std::same_as<Clean, std::string> ||
        std::same_as<Clean, std::string_view>)
    {
        return cnetmod::json::object({{"type", "string"}});
    }
    else if constexpr (std::same_as<Clean, cnetmod::json::document>)
    {
        return cnetmod::json::object({{"type", "object"}});
    }
    else if constexpr (detail::is_vector_v<Clean>)
    {
        return cnetmod::json::object({
            {"type", "array"},
            {"items", json_schema_for<typename detail::unwrap_vector<Clean>::type>(depth + 1)},
        });
    }
    else if constexpr (std::is_aggregate_v<Clean> && !std::is_array_v<Clean>)
    {
        auto properties = cnetmod::json::object();
        auto required = cnetmod::json::array();

        constexpr std::size_t count = boost::pfr::tuple_size_v<Clean>;
        [&]<std::size_t... Is>(std::index_sequence<Is...>)
        {
            (([&]
            {
                using FieldT = std::remove_cvref_t<
                    boost::pfr::tuple_element_t<Is, Clean>>;
                const std::string name{boost::pfr::get_name<Is, Clean>()};
                properties[name] = json_schema_for<FieldT>(depth + 1);
                if constexpr (!detail::is_optional_v<FieldT>)
                    required.get_array().emplace_back(name);
            }()), ...);
        }(std::make_index_sequence<count>{});

        auto schema = cnetmod::json::object({
            {"type", "object"},
            {"properties", std::move(properties)},
        });
        if (!required.get_array().empty())
            schema["required"] = std::move(required);
        return schema;
    }
    else
    {
        return cnetmod::json::object({{"type", "object"}});
    }
}

namespace detail {

template <typename FieldT>
[[nodiscard]] auto decode_pfr_field(FieldT& target, const cnetmod::json::document& node) -> bool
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
        Inner value{};
        if (!decode_pfr_field(value, node))
            return false;
        target = std::move(value);
        return true;
    }
    else if constexpr (std::same_as<Clean, cnetmod::json::document>)
    {
        target = node;
        return true;
    }
    else if constexpr (is_vector_v<Clean>)
    {
        if (!node.is_array())
            return false;
        using Elem = typename unwrap_vector<Clean>::type;
        target.clear();
        target.reserve(node.get_array().size());
        for (const auto& item : node.get_array())
        {
            Elem elem{};
            if (!decode_pfr_field(elem, item))
                return false;
            target.push_back(std::move(elem));
        }
        return true;
    }
    else if constexpr (std::same_as<Clean, bool> || std::integral<Clean> ||
        std::floating_point<Clean> || std::same_as<Clean, std::string>)
    {
        auto parsed = cnetmod::json::from_document<Clean>(node);
        if (!parsed)
            return false;
        target = std::move(*parsed);
        return true;
    }
    else if constexpr (std::is_aggregate_v<Clean> && !std::is_array_v<Clean>)
    {
        if (!node.is_object())
            return false;
        bool ok = true;
        constexpr std::size_t count = boost::pfr::tuple_size_v<Clean>;
        [&]<std::size_t... Is>(std::index_sequence<Is...>)
        {
            (([&]
            {
                if (!ok)
                    return;
                using SubT = std::remove_cvref_t<boost::pfr::tuple_element_t<Is, Clean>>;
                const std::string name{boost::pfr::get_name<Is, Clean>()};
                if (!node.contains(name))
                {
                    if constexpr (!is_optional_v<SubT>)
                        ok = false;
                    return;
                }
                ok = decode_pfr_field(boost::pfr::get<Is>(target), node[name]);
            }()), ...);
        }(std::make_index_sequence<count>{});
        return ok;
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

} // namespace detail

/// Zero-macro JSON body decoder: uses cnetmod::json::parse_lenient first, falling back
/// to compile-time PFR aggregate decoding when the DTO has no CNETMOD_JSON macro.
template <typename BodyDto>
[[nodiscard]] auto decode_request_body(std::string_view raw) -> std::optional<BodyDto>
{
    if (auto decoded = cnetmod::json::parse_lenient<BodyDto>(raw))
        return std::move(*decoded);

    if constexpr (std::is_aggregate_v<BodyDto> && !std::is_array_v<BodyDto>)
    {
        auto doc = cnetmod::json::parse_document(raw);
        if (!doc)
            return std::nullopt;
        BodyDto out{};
        if (detail::decode_pfr_field(out, *doc))
            return out;
    }
    return std::nullopt;
}

namespace detail {

template <typename FieldT>
[[nodiscard]] auto encode_pfr_field(const FieldT& value) -> cnetmod::json::document
{
    using Clean = std::remove_cvref_t<FieldT>;
    if constexpr (is_optional_v<Clean>)
    {
        if (!value.has_value())
            return cnetmod::json::document(nullptr);
        return encode_pfr_field(*value);
    }
    else if constexpr (std::same_as<Clean, cnetmod::json::document>)
    {
        return value;
    }
    else if constexpr (is_vector_v<Clean>)
    {
        auto arr = cnetmod::json::array();
        arr.get_array().reserve(value.size());
        for (const auto& item : value)
            arr.get_array().push_back(encode_pfr_field(item));
        return arr;
    }
    else if constexpr (std::same_as<Clean, bool> || std::integral<Clean> ||
        std::floating_point<Clean> || std::same_as<Clean, std::string>)
    {
        return cnetmod::json::document(value);
    }
    else if constexpr (std::is_aggregate_v<Clean> && !std::is_array_v<Clean>)
    {
        auto obj = cnetmod::json::object();
        constexpr std::size_t count = boost::pfr::tuple_size_v<Clean>;
        [&]<std::size_t... Is>(std::index_sequence<Is...>)
        {
            ((obj[std::string{boost::pfr::get_name<Is, Clean>()}] =
                  encode_pfr_field(boost::pfr::get<Is>(value))), ...);
        }(std::make_index_sequence<count>{});
        return obj;
    }
    else
    {
        return cnetmod::json::document(nullptr);
    }
}

} // namespace detail

/// Zero-macro JSON response encoder for arbitrary C++23 aggregate DTOs.
template <typename RespDto>
[[nodiscard]] auto encode_response_body(const RespDto& value) -> cnetmod::json::document
{
    return detail::encode_pfr_field(value);
}

} // namespace cnetboot::framework::web
