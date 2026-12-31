module cnetboot.framework.web.wire;

import std;
import cnetmod.json;
#ifdef CNETBOOT_WITH_GRPC
import cnetmod.protocol.grpc;
#endif

namespace cnetboot::framework::web::wire {
#ifdef CNETBOOT_WITH_GRPC
namespace grpc = cnetmod::grpc;
namespace proto = cnetmod::grpc::proto;
#endif

auto scan(std::span<const field> fields, std::string_view bytes, const receiver& accept) -> bool
{
#ifdef CNETBOOT_WITH_GRPC
    bool valid = true;
    auto consume = [&](const proto::field_view& item) -> bool {
        if (!item.number || item.number > 536870911)
            return false;
        auto it = std::ranges::lower_bound(fields, item.number, {}, &field::number);
        if (it == fields.end() || it->number != item.number)
            return true;
        auto type = std::string_view{it->type}.substr(it->type.find_last_of(' ') + 1);
        auto emit = [&](scalar value) {
            if (valid)
                valid = accept(*it, std::move(value));
        };
        // Proto3 clients pack repeated numeric fields by default.
        if (it->type.starts_with("repeated ") && item.type == proto::wire_type::length_delimited &&
            (type == "double" || type == "float" || type == "bool" || type == "int32" || type == "int64" ||
                type == "uint32" || type == "uint64"))
        {
            std::size_t pos = 0;
            while (pos < item.bytes.size())
            {
                if (type == "double" || type == "float")
                {
                    const std::size_t width = type == "double" ? 8 : 4;
                    if (item.bytes.size() - pos < width)
                        return false;
                    std::uint64_t bits = 0;
                    for (std::size_t i = 0; i < width; ++i)
                        bits |= std::uint64_t(std::to_integer<unsigned>(item.bytes[pos++])) << (8 * i);
                    if (width == 8)
                        emit(std::bit_cast<double>(bits));
                    else
                        emit(std::bit_cast<float>(static_cast<std::uint32_t>(bits)));
                }
                else
                {
                    auto n = proto::decode_varint(item.bytes, pos);
                    if (!n)
                        return false;
                    emit(*n);
                }
            }
        }
        else if (type == "double" && item.type == proto::wire_type::fixed64)
            emit(std::bit_cast<double>(item.fixed64_value));
        else if (type == "float" && item.type == proto::wire_type::fixed32)
            emit(std::bit_cast<float>(item.fixed32_value));
        else if (type == "bool" || type == "int32" || type == "uint32" || type == "int64" ||
            type == "uint64")
        {
            if (item.type != proto::wire_type::varint)
                return false;
            emit(item.varint_value);
        }
        else
        {
            if (item.type != proto::wire_type::length_delimited || type == "double" || type == "float")
                return false;
            emit(std::string{reinterpret_cast<const char*>(item.bytes.data()), item.bytes.size()});
        }
        return valid;
    };
    auto parsed = proto::visit_message(std::as_bytes(std::span{bytes}), [&](const auto& item) {
        if (valid)
            valid = consume(item);
    });
    return parsed && valid;
#else
    return false;
#endif
}

// Dynamic route parameters have no compile-time member table.
auto decode(std::span<const field> fields, std::string_view bytes) -> std::optional<values>
{
    std::vector<field> order(fields.begin(), fields.end());
    std::ranges::sort(order, {}, &field::number);
    values result;
    if (!scan(order, bytes, [&](const field& f, scalar value) {
            result.emplace(f.number, std::move(value));
            return true;
        }))
        return std::nullopt;
    return result;
}

void append(std::vector<std::byte>& bytes, std::uint32_t id, const scalar& value)
{
#ifdef CNETBOOT_WITH_GRPC
    std::visit(
        [&](const auto& v) {
            using V = std::remove_cvref_t<decltype(v)>;
            if constexpr (std::same_as<V, std::string>)
                proto::append_string(bytes, id, v);
            else if constexpr (std::same_as<V, std::uint64_t>)
                proto::append_uint64(bytes, id, v);
            else
            {
                using Bits = std::conditional_t<sizeof(V) == 4, std::uint32_t, std::uint64_t>;
                proto::append_key(
                    bytes,
                    id,
                    sizeof(V) == 4 ? proto::wire_type::fixed32 : proto::wire_type::fixed64);
                auto bits = std::bit_cast<Bits>(v);
                for (unsigned i = 0; i < sizeof(V); ++i)
                    bytes.push_back(static_cast<std::byte>((bits >> (8 * i)) & 255));
            }
        },
        value);
#endif
}

auto encode(const values& fields) -> std::string
{
    std::vector<std::byte> bytes;
    for (const auto& [id, value] : fields)
        append(bytes, id, value);
    if (bytes.empty())
        return {};
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace cnetboot::framework::web::wire
