module;
#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>

export module cnetboot.framework.web.wire;

import std;
import cnetmod.coro.cancel;
import cnetmod.json;
import cnetmod.coro.task;
import cnetmod.protocol.http;

export namespace cnetboot::framework::web::wire {

enum class format
{
    json,
    protobuf,
    grpc_json,
    grpc_proto
};
struct empty_request
{};
struct negotiation
{
    format input{};
    format output{};
};

struct field
{
    std::uint32_t number;
    std::string name;
    std::string type;
    std::size_t index{};
};

struct arguments
{
    std::map<std::string, std::string, std::less<>> path;
    std::string query;
};

struct call
{
    std::chrono::steady_clock::time_point deadline{std::chrono::steady_clock::time_point::max()};
    cnetmod::cancel_token* cancellation{};
    std::string traceparent;
    std::weak_ptr<cnetmod::http::request_body_stream> stream;
    bool cancelled() const noexcept
    {
        if (auto active = stream.lock(); active && active->error())
            return true;
        return (cancellation && cancellation->is_cancelled()) ||
            std::chrono::steady_clock::now() >= deadline;
    }
};

inline auto current_call(cnetmod::http::request_context& req) -> call
{
    return req.scope().find<call>() ? *req.scope().find<call>()
                                    : call{
                                          .cancellation = &req.cancellation_token(),
                                          .traceparent = std::string(req.get_header("traceparent"))
                                      };
}

void finalize_streams(cnetmod::http::router&, std::vector<cnetmod::http::middleware_fn>&);
struct stream_message
{};
struct contract
{
    std::string http_path;
    std::string rpc_path;
    std::string request_name;
    std::string response_name;
    std::map<std::string, std::string> definitions;
    std::size_t max_bytes{};
    std::string verb;
    int success_status{200};
    std::vector<field> arguments;
    std::set<std::string> path_keys;
    std::function<std::optional<std::string>(std::string_view, bool)> normalize;
    std::function<std::optional<std::string>(std::string_view, bool)> render;
};

// The original HTTP URL always wins on HTTP endpoints.
inline auto route_parameter(const cnetmod::http::request_context& req, std::string_view key)
    -> std::string_view
{
    const auto* ep = req.endpoint();
    const auto* binding = ep ? ep->metadata.find<contract>() : nullptr;
    if (!binding || req.path() != binding->rpc_path)
        return req.param(key);
    if (const auto* args = req.scope().find<arguments>())
        if (auto it = args->path.find(key); it != args->path.end())
            return it->second;
    std::string name{key};
    for (auto& ch : name)
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
    return req.get_header("x-cnetboot-path-" + name);
}

inline auto route_query(const cnetmod::http::request_context& req) -> std::string_view
{
    const auto* ep = req.endpoint();
    const auto* binding = ep ? ep->metadata.find<contract>() : nullptr;
    if (const auto* args = req.scope().find<arguments>(); args && !args->query.empty())
        return args->query;
    return binding && req.path() == binding->rpc_path ? req.get_header("x-cnetboot-query")
                                                      : req.query_string();
}

using scalar = std::variant<std::string, std::uint64_t, double, float>;
using receiver = std::function<bool(const field&, scalar)>;
auto scan(std::span<const field>, std::string_view, const receiver&) -> bool;
void append(std::vector<std::byte>&, std::uint32_t, const scalar&);
using values = std::multimap<std::uint32_t, scalar>;

void bind_arguments(contract&, std::vector<field> body);
auto prepare(cnetmod::http::request_context&, const contract&) -> cnetmod::task<bool>;
auto payload(std::string_view bytes, format input, std::size_t limit) -> std::optional<std::string_view>;
auto enabled() noexcept -> bool;
auto definition(std::string_view name, std::span<const field> fields) -> std::string;
inline bool declare_definition(
    std::map<std::string, std::string>& catalog,
    const std::string& key,
    std::string body)
{
    auto [it, added] = catalog.try_emplace(key, std::move(body));
    if (!added && it->second != body)
        throw std::logic_error("ambiguous DTO name " + key);
    return added;
}
auto export_proto(const cnetmod::http::router& routes) -> std::string;
auto decode(std::span<const field> fields, std::string_view bytes) -> std::optional<values>;
auto encode(const values& fields) -> std::string;
auto negotiate(cnetmod::http::request_context& req, const contract& binding) -> std::optional<negotiation>;
using bindings = std::vector<contract>;
auto schema_for(const bindings&) -> std::string;
auto stream_name(std::string_view path) -> std::string;
void mount_stream(
    cnetmod::http::router&,
    const std::string&,
    cnetmod::http::endpoint_metadata,
    std::size_t);
void record(cnetmod::http::router&, const contract&);
auto install_runtime(cnetmod::http::router&, std::function<bool()> serving, bool reflect)
    -> std::shared_ptr<bindings>;
auto prometheus(const bindings&) -> std::string;
auto observe(std::string_view path) -> std::function<void(bool)>;
auto adapt_errors() -> cnetmod::http::middleware_fn;
using operation = std::function<cnetmod::task<std::optional<std::string>>(std::string_view)>;
auto invoke(
    cnetmod::http::request_context& req,
    const contract& binding,
    negotiation media,
    int success,
    operation handler) -> cnetmod::task<void>;

auto resolve(std::string_view name, std::vector<field> fields, std::string_view history)
    -> std::vector<field>;
auto history() -> std::string_view;
auto identifier(std::string_view name) -> std::string;
auto rpc_name(std::string_view tag, std::string_view operation) -> std::string;

template <class T>
struct message;
template <class T>
struct list_value
{
    std::vector<T> items;
};
struct json_value
{
    std::string json;
};

// Decimal text never passes through binary floating point.
struct decimal
{
    std::string value{"0"};
    static auto valid(std::string_view s) -> bool
    {
        if (s.starts_with('-'))
            s.remove_prefix(1);
        if (s.empty() || s.front() == '.' || s.back() == '.')
            return false;
        bool dot = false;
        for (char ch : s)
            if (ch == '.' && !dot)
                dot = true;
            else if (ch < '0' || ch > '9')
                return false;
        return true;
    }
};
using bytes = std::vector<std::byte>;
using uuid = std::array<std::byte, 16>;

namespace codec {
template <class T>
concept uuid_like = requires(const T& value) {
    { value.to_string() } -> std::same_as<std::string>;
    { T::from_string(std::string_view{}) } -> std::same_as<std::optional<T>>;
    { value.is_nil() } -> std::same_as<bool>;
};
template <class T>
concept timestamp = requires {
    typename T::clock;
    requires std::same_as<typename T::clock, std::chrono::system_clock>;
};
template <class T>
concept mapping = requires {
    typename T::mapped_type;
    typename T::key_type;
};
template <class T>
struct choice : std::false_type
{};
template <class... T>
struct choice<std::variant<T...>> : std::true_type
{};
template <class K, class V>
struct entry
{
    K key{};
    V value{};
};
template <class T>
struct pair_type : std::false_type
{};
template <class K, class V>
struct pair_type<entry<K, V>> : std::true_type
{
    using key = K;
    using value_type = V;
};
template <class T>
constexpr bool nested = (std::is_aggregate_v<T> || choice<T>::value) &&
    !std::same_as<T, cnetmod::json::document> && !std::same_as<T, decimal> && !std::same_as<T, uuid> &&
    !uuid_like<T> && !timestamp<T>;

template <class T>
struct traits
{
    using type = T;
    static constexpr bool optional = false, repeated = false;
};
template <class T>
struct traits<std::optional<T>> : traits<T>
{
    static constexpr bool optional = true;
};
template <class T>
struct traits<std::vector<T>> : traits<T>
{
    static constexpr bool repeated = true;
};
template <>
struct traits<bytes>
{
    using type = bytes;
    static constexpr bool optional = false, repeated = false;
};
template <mapping T>
struct traits<T>
{
    using type = entry<typename T::key_type, typename T::mapped_type>;
    static constexpr bool optional = false, repeated = true;
};
template <class T>
using base = std::conditional_t<
    traits<T>::optional && traits<T>::repeated,
    list_value<typename traits<T>::type>,
    typename traits<T>::type>;

template <class T>
struct is_list : std::false_type
{};
template <class T>
struct is_list<list_value<T>> : std::true_type
{
    using element = T;
};

template <class T>
auto name() -> std::string
{
    if constexpr (std::same_as<T, std::string> || std::same_as<T, cnetmod::json::document>)
        return "string";
    else if constexpr (std::same_as<T, bytes> || std::same_as<T, uuid>)
        return "bytes";
    else if constexpr (uuid_like<T> || std::same_as<T, decimal>)
        return "string";
    else if constexpr (timestamp<T>)
        return "int64";
    else if constexpr (std::is_enum_v<T>)
        return name<std::underlying_type_t<T>>();
    else if constexpr (choice<T>::value)
        return message<T>::key();
    else if constexpr (pair_type<T>::value)
        return "Entry" + identifier(name<typename pair_type<T>::key>()) +
            identifier(name<typename pair_type<T>::value_type>());
    else if constexpr (is_list<T>::value)
        return "ListOf" + identifier(name<typename is_list<T>::element>());
    else if constexpr (std::same_as<T, bool>)
        return "bool";
    else if constexpr (std::same_as<T, double>)
        return "double";
    else if constexpr (std::same_as<T, float>)
        return "float";
    else if constexpr (std::integral<T>)
        return std::string(std::is_signed_v<T> ? "int" : "uint") + (sizeof(T) <= 4 ? "32" : "64");
    else
    {
        static_assert(std::is_aggregate_v<T>, "RPC DTO must be a public aggregate");
#if defined(_MSC_VER) && !defined(__clang__)
        std::string_view sig = __FUNCSIG__;
        sig = sig.substr(sig.find("name<") + 5);
        sig = sig.substr(0, sig.rfind(">(void)"));
#else
        std::string_view sig = __PRETTY_FUNCTION__;
        sig = sig.substr(sig.find("T = ") + 4);
        sig = sig.substr(0, sig.find_first_of(";]"));
#endif
        return identifier(sig);
    }
}

template <class T>
auto describe() -> std::string
{
    return (traits<T>::optional ? "optional " : traits<T>::repeated ? "repeated " : "") + name<base<T>>();
}

template <class T>
auto read(const scalar& v, unsigned depth) -> std::optional<T>
{
    if constexpr (std::same_as<T, std::string> || std::floating_point<T>)
        return std::get<T>(v);
    else if constexpr (std::integral<T> || std::is_enum_v<T>)
        return static_cast<T>(std::get<std::uint64_t>(v));
    else if constexpr (std::same_as<T, decimal>)
    {
        const auto& text = std::get<std::string>(v);
        if (!decimal::valid(text))
            return std::nullopt;
        return decimal{text};
    }
    else if constexpr (uuid_like<T>)
        return T::from_string(std::get<std::string>(v));
    else if constexpr (timestamp<T>)
        return T{typename T::duration{static_cast<typename T::rep>(std::get<std::uint64_t>(v))}};
    else if constexpr (std::same_as<T, bytes> || std::same_as<T, uuid>)
    {
        const auto& raw = std::get<std::string>(v);
        auto view = std::as_bytes(std::span{raw});
        T out{};
        if constexpr (std::same_as<T, uuid>)
        {
            if (view.size() != out.size())
                return std::nullopt;
        }
        else
            out.resize(view.size());
        std::ranges::copy(view, out.begin());
        return out;
    }
    else if constexpr (std::same_as<T, cnetmod::json::document>)
    {
        auto doc = cnetmod::json::parse<T>(std::get<std::string>(v));
        if (doc)
            return std::move(*doc);
        return std::nullopt;
    }
    else
        return message<T>{}.parse(std::get<std::string>(v), depth + 1);
}

template <class T>
auto write(const T& v, unsigned depth) -> scalar
{
    if constexpr (std::integral<T> || std::is_enum_v<T>)
        return static_cast<std::uint64_t>(v);
    else if constexpr (timestamp<T>)
        return static_cast<std::uint64_t>(v.time_since_epoch().count());
    else if constexpr (std::same_as<T, decimal>)
    {
        if (!decimal::valid(v.value))
            throw std::invalid_argument("invalid decimal");
        return v.value;
    }
    else if constexpr (uuid_like<T>)
        return v.to_string();
    else if constexpr (std::same_as<T, bytes> || std::same_as<T, uuid>)
        return v.empty() ? std::string{} : std::string(reinterpret_cast<const char*>(v.data()), v.size());
    else if constexpr (std::same_as<T, std::string> || std::floating_point<T>)
        return v;
    else if constexpr (std::same_as<T, cnetmod::json::document>)
        return cnetmod::json::write(v).value();
    else
        return message<T>{}.serialize(v, depth + 1);
}
} // namespace codec

template <class T>
struct message
{
    template <class Fn>
    static void visit(Fn fn)
    {
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (fn.template operator()<I, boost::pfr::tuple_element_t<I, T>>(), ...);
        }(std::make_index_sequence<boost::pfr::tuple_size_v<T>>{});
    }

    static auto fields() -> const std::vector<field>&
    {
        static const auto layout = [] {
            std::vector<field> out;
            visit([&]<std::size_t I, class V> {
                auto name = std::string(boost::pfr::get_name<I, T>());
                if constexpr (requires { cnetmod::json::document_traits<T>::fields(); })
                {
                    T probe{};
                    const void* address = &boost::pfr::get<I>(probe);
                    const bool visible = std::apply(
                        [&](const auto&... member) {
                            return ((address == static_cast<const void*>(&(probe.*member.member))) || ...);
                        },
                        cnetmod::json::document_traits<T>::fields());
                    if (!visible)
                        return;
                }
                if constexpr (requires { T::protobuf_name(std::string_view{}); })
                    name = T::protobuf_name(name);
                if (!name.empty())
                    out.push_back({0, name, codec::describe<V>(), I});
            });
            return resolve(codec::name<T>(), std::move(out), history());
        }();
        return layout;
    }

    static auto declare(std::map<std::string, std::string>& catalog) -> std::string
    {
        auto key = codec::name<T>();
        if (declare_definition(catalog, key, definition(key, fields())))
            visit([&]<std::size_t I, class V> {
                using U = codec::base<V>;
                if constexpr (codec::nested<U>)
                    message<U>::declare(catalog);
            });
        return key;
    }

    auto parse(std::string_view bytes, unsigned depth = 0) const -> std::optional<T>
    {
        if (depth > 64)
            return std::nullopt;
        static const auto sorted = [] {
            auto order = fields();
            std::ranges::sort(order, {}, &field::number);
            return order;
        }();
        using setter = bool (*)(T&, const scalar&, unsigned);
        static const auto assign = [] {
            std::array<setter, boost::pfr::tuple_size_v<T>> table{};
            visit([&]<std::size_t I, class V> {
                table[I] = [](T& dto, const scalar& data, unsigned level) {
                    auto& target = boost::pfr::get<I>(dto);
                    auto value = codec::read<codec::base<V>>(data, level);
                    if (!value)
                        return false;
                    if constexpr (codec::traits<V>::optional && codec::traits<V>::repeated)
                        target = std::move(value->items);
                    else if constexpr (codec::mapping<V>)
                        target.insert_or_assign(std::move(value->key), std::move(value->value));
                    else if constexpr (codec::traits<V>::repeated)
                        target.push_back(std::move(*value));
                    else
                        target = std::move(*value);
                    return true;
                };
            });
            return table;
        }();
        T obj{};
        if (!scan(sorted, bytes, [&](const field& f, const scalar& data) {
                return assign[f.index](obj, data, depth);
            }))
            return std::nullopt;
        return obj;
    }

    auto serialize(const T& obj, unsigned depth = 0) const -> std::string
    {
        if (depth > 64)
            throw std::length_error("RPC DTO nesting limit");
        static const auto numbers = [] {
            std::array<std::uint32_t, boost::pfr::tuple_size_v<T>> ids{};
            for (auto& f : fields())
                ids[f.index] = f.number;
            return ids;
        }();
        std::vector<std::byte> out;
        out.reserve(64);
        visit([&]<std::size_t I, class V> {
            if (!numbers[I])
                return;
            const auto& v = boost::pfr::get<I>(obj);
            auto add = [&](const auto& elem) {
                append(out, numbers[I], codec::write(elem, depth));
            };
            if constexpr (codec::traits<V>::optional && codec::traits<V>::repeated)
            {
                if (v)
                    add(codec::base<V>{*v});
            }
            else if constexpr (codec::mapping<V>)
            {
                std::vector<typename V::key_type> keys;
                for (const auto& [key, value] : v)
                    keys.push_back(key);
                std::ranges::sort(keys);
                for (const auto& key : keys)
                    add(codec::base<V>{key, v.at(key)});
            }
            else if constexpr (codec::traits<V>::optional)
            {
                if (v)
                    add(*v);
            }
            else if constexpr (codec::traits<V>::repeated)
            {
                for (const auto& item : v)
                    add(item);
            }
            else
                add(v);
        });
        if (out.empty())
            return {};
        return {reinterpret_cast<const char*>(out.data()), out.size()};
    }
};

template <class... Ts>
struct message<std::variant<Ts...>>
{
    using type = std::variant<Ts...>;
    static auto key() -> std::string
    {
        std::string out = "Choice";
        ((out += identifier(codec::name<Ts>())), ...);
        return out;
    }
    static auto fields() -> const std::vector<field>&
    {
        static const auto data = [] {
            std::vector<field> result;
            std::uint32_t n = 0;
            auto add = [&](std::string name) {
                ++n;
                result.push_back({n, "value_" + std::to_string(n), name, n - 1});
            };
            (add(codec::name<Ts>()), ...);
            return result;
        }();
        return data;
    }
    static auto declare(std::map<std::string, std::string>& catalog) -> std::string
    {
        auto body = "message " + key() + " {\n  oneof selection {\n";
        for (auto& f : fields())
            body += std::format("    {} {} = {};\n", f.type, f.name, f.number);
        if (declare_definition(catalog, key(), body + "  }\n}\n\n"))
            (
                []<class U>(auto& all) {
                    if constexpr (codec::nested<U>)
                        message<U>::declare(all);
                }.template operator()<Ts>(catalog),
                ...);
        return key();
    }
    auto serialize(const type& value, unsigned depth = 0) const -> std::string
    {
        if (depth > 64)
            throw std::length_error("RPC DTO nesting limit");
        return std::visit(
            [&](const auto& v) {
                return encode({{static_cast<std::uint32_t>(value.index() + 1), codec::write(v, depth)}});
            },
            value);
    }
    auto parse(std::string_view raw, unsigned depth = 0) const -> std::optional<type>
    {
        if (depth > 64)
            return std::nullopt;
        std::optional<type> value;
        if (!scan(fields(), raw, [&](const field& f, const scalar& data) {
                return [&]<std::size_t... I>(std::index_sequence<I...>) {
                    return (
                        (f.index == I &&
                            [&] {
                                auto v = codec::read<std::variant_alternative_t<I, type>>(data, depth);
                                if (!v)
                                    return false;
                                value.emplace(std::in_place_index<I>, std::move(*v));
                                return true;
                            }()) ||
                        ...);
                }(std::index_sequence_for<Ts...>{});
            }))
            return std::nullopt;
        return value;
    }
};

} // namespace cnetboot::framework::web::wire
