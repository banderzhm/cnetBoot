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
template <typename T>
[[nodiscard]] auto json_schema_for() -> cnetmod::json::document
{
    using Clean = std::remove_cvref_t<T>;

    if constexpr (detail::is_optional_v<Clean>)
    {
        return json_schema_for<typename detail::unwrap_optional<Clean>::type>();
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
            {"items", json_schema_for<typename detail::unwrap_vector<Clean>::type>()},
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
                properties[name] = json_schema_for<FieldT>();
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

} // namespace cnetboot::framework::web
