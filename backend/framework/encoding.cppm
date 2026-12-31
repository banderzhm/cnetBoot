
/** @brief Shared hex encoding and constant-time comparison primitives. */
export module cnetboot.framework.encoding;

import std;

export namespace cnetboot::framework {

[[nodiscard]] inline auto to_hex(std::span<const std::uint8_t> bytes) -> std::string
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto b : bytes)
    {
        out.push_back(digits[b >> 4u]);
        out.push_back(digits[b & 0x0Fu]);
    }
    return out;
}

[[nodiscard]] inline auto from_hex(std::string_view hex) -> std::optional<std::vector<std::uint8_t>>
{
    if (hex.size() % 2 != 0)
        return std::nullopt;
    auto nibble = [](char ch) noexcept -> int {
        if (ch >= '0' && ch <= '9')
            return ch - '0';
        if (ch >= 'a' && ch <= 'f')
            return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F')
            return ch - 'A' + 10;
        return -1;
    };
    std::vector<std::uint8_t> out(hex.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return out;
}

[[nodiscard]] inline auto constant_time_equal(std::string_view a, std::string_view b) noexcept -> bool
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

} // namespace cnetboot::framework
