export module cnetboot.framework.web.query;

import std;
import cnetboot.framework.error;
import cnetboot.framework.pagination;

export namespace cnetboot::framework::web::query {

enum class binding_error_kind
{
    missing,
    invalid,
    duplicate,
    unknown,
};

struct binding_error
{
    binding_error_kind kind;
    std::string field;
};

enum class unknown_fields
{
    ignore,
    reject,
};

class parameters
{
public:
    [[nodiscard]] static auto parse(std::string_view raw)
        -> std::expected<parameters, binding_error>;
    [[nodiscard]] auto get(std::string_view key) const
        -> std::optional<std::string_view>;
    [[nodiscard]] auto check_keys(std::span<const std::string_view> allowed) const
        -> std::expected<void, binding_error>;

private:
    std::unordered_map<std::string, std::string> values_;
};

template <typename Owner, typename Value>
struct field_binding
{
    std::string_view name;
    Value Owner::*member;
    bool is_required;
    Value fallback;
};

template <typename Owner, typename Value>
[[nodiscard]] auto required(std::string_view name, Value Owner::*member)
    -> field_binding<Owner, Value>
{
    return {name, member, true, {}};
}

template <typename Owner, typename Value>
[[nodiscard]] auto defaulted(std::string_view name, Value Owner::*member,
    std::type_identity_t<Value> fallback) -> field_binding<Owner, Value>
{
    return {name, member, false, std::move(fallback)};
}

template <typename Owner, typename Value>
[[nodiscard]] auto optional(std::string_view name, std::optional<Value> Owner::*member)
    -> field_binding<Owner, std::optional<Value>>
{
    return {name, member, false, std::nullopt};
}

namespace detail {
template <typename T>
struct optional_value
{
    static constexpr bool present = false;
};
template <typename T>
struct optional_value<std::optional<T>>
{
    static constexpr bool present = true;
    using type = T;
};

template <typename T>
[[nodiscard]] auto scalar(std::string_view text) -> std::optional<T>
{
    if constexpr (std::same_as<T, std::string>)
    {
        return std::string{text};
    }
    else if constexpr (optional_value<T>::present)
    {
        auto parsed = scalar<typename optional_value<T>::type>(text);
        if (!parsed)
            return std::nullopt;
        return std::optional<T>{std::in_place, std::move(*parsed)};
    }
    else if constexpr (std::same_as<T, bool>)
    {
        if (text.size() != 1 || (text.front() != '0' && text.front() != '1'))
            return std::nullopt;
        return text.front() == '1';
    }
    else
    {
        static_assert(std::integral<T> || std::floating_point<T>,
            "query fields must be string, numeric, bool or optional scalar");
        if (text.empty())
            return std::nullopt;
        T value{};
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            return std::nullopt;
        if constexpr (std::floating_point<T>)
            if (!std::isfinite(value))
                return std::nullopt;
        return value;
    }
}
} // namespace detail

template <typename T, typename... Fields>
[[nodiscard]] auto bind(std::string_view raw, unknown_fields policy, const Fields&... fields)
    -> std::expected<T, binding_error>
{
    auto source = parameters::parse(raw);
    if (!source)
        return std::unexpected{source.error()};
    if (policy == unknown_fields::reject)
    {
        const std::array<std::string_view, sizeof...(Fields)> names{fields.name...};
        if (auto keys = source->check_keys(names); !keys)
            return std::unexpected{keys.error()};
    }
    T result{};
    std::optional<binding_error> error;
    const auto assign = [&]<typename Owner, typename Value>(const field_binding<Owner, Value>& field)
    {
        static_assert(std::same_as<T, Owner>,
            "query bindings must belong to the destination type");
        if (error)
            return;
        const auto text = source->get(field.name);
        if (!text)
        {
            if (field.is_required)
                error = binding_error{binding_error_kind::missing, std::string{field.name}};
            else
                result.*field.member = field.fallback;
            return;
        }
        auto parsed = detail::scalar<Value>(*text);
        if (!parsed)
            error = binding_error{binding_error_kind::invalid, std::string{field.name}};
        else
            result.*field.member = std::move(*parsed);
    };
    (assign(fields), ...);
    if (error)
        return std::unexpected{std::move(*error)};
    return result;
}

[[nodiscard]] auto value(std::string_view query, std::string_view key) -> std::optional<std::string>;


[[nodiscard]] auto integer(std::string_view query, std::string_view key) -> std::optional<int>;


[[nodiscard]] auto decimal(std::string_view query, std::string_view key) -> std::optional<double>;


[[nodiscard]] auto integer_list(std::string_view query, std::string_view key) -> std::optional<std::vector<int>>;

/**
 * @brief Parses an unsigned decimal route identifier.
 *
 * @param raw Route parameter text.
 * @return The positive identifier, or std::nullopt when the text is empty,
 * malformed, zero, or outside the uint64_t range.
 */
[[nodiscard]] auto path_id(std::string_view raw) -> std::optional<std::uint64_t>;

template<std::integral T>
[[nodiscard]] auto path_id_as(std::string_view raw) -> std::optional<T>
{
    const auto value = path_id(raw);
    if (!value || !std::in_range<T>(*value)) return std::nullopt;
    return static_cast<T>(*value);
}

/**
 * @brief Parses and clamps pagination parameters (page + pageSize/page_size)
 *        within safe database bounds.
 */
[[nodiscard]] auto page(std::string_view query,
    cnetboot::framework::pagination::page_bounds bounds = {})
    -> cnetboot::framework::pagination::page_request;

/**
 * @brief Strictly parses and validates pagination parameters, rejecting malformed
 *        or oversized page/pageSize/offset inputs with request_invalid_argument (400).
 */
[[nodiscard]] auto strict_page(std::string_view query,
    cnetboot::framework::pagination::page_bounds bounds = {})
    -> std::expected<cnetboot::framework::pagination::page_request,
        cnetboot::framework::error::error_code>;

} // namespace cnetboot::framework::web::query
