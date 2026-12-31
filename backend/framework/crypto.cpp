module;

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

module cnetboot.framework.crypto;

import std;
import cnetboot.framework.encoding;

namespace cnetboot::framework::crypto {

auto sha256_bytes(std::span<const std::byte> data) -> std::array<std::uint8_t, 32>
{
    std::array<std::uint8_t, 32> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest.data());
    return digest;
}

auto sha256_bytes(std::string_view text) -> std::array<std::uint8_t, 32>
{
    return sha256_bytes(std::as_bytes(std::span{text}));
}

auto sha256_hex(std::span<const std::byte> data) -> std::string
{
    return cnetboot::framework::to_hex(sha256_bytes(data));
}

auto sha256_hex(std::string_view text) -> std::string
{
    return cnetboot::framework::to_hex(sha256_bytes(text));
}

auto hmac_sha256(std::span<const std::uint8_t> key, std::string_view data) -> std::array<std::uint8_t, 32>
{
    std::array<std::uint8_t, 32> mac{};
    unsigned int mac_len = 0;
    HMAC(
        EVP_sha256(),
        key.data(),
        static_cast<int>(key.size()),
        reinterpret_cast<const unsigned char*>(data.data()),
        data.size(),
        mac.data(),
        &mac_len);
    return mac;
}

auto hmac_sha256(std::string_view key, std::string_view data) -> std::array<std::uint8_t, 32>
{
    return hmac_sha256(
        std::span<const std::uint8_t>{reinterpret_cast<const std::uint8_t*>(key.data()), key.size()},
        data);
}

auto hmac_sha256_hex(std::string_view key, std::string_view data) -> std::string
{
    return cnetboot::framework::to_hex(hmac_sha256(key, data));
}

auto base64_encode(std::span<const std::uint8_t> bytes) -> std::string
{
    if (bytes.empty())
        return {};
    std::string out(((bytes.size() + 2) / 3) * 4, '\0');
    const int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(out.data()),
        bytes.data(),
        static_cast<int>(bytes.size()));
    if (written < 0)
        return {};
    out.resize(static_cast<std::size_t>(written));
    return out;
}

auto base64_decode(std::string_view encoded) -> std::optional<std::vector<std::uint8_t>>
{
    if (encoded.empty())
        return std::vector<std::uint8_t>{};
    if (encoded.size() % 4 != 0)
        return std::nullopt;
    std::size_t padding = 0;
    if (encoded.ends_with("=="))
        padding = 2;
    else if (encoded.ends_with("="))
        padding = 1;

    std::vector<std::uint8_t> out((encoded.size() / 4) * 3);
    const int written = EVP_DecodeBlock(
        out.data(),
        reinterpret_cast<const unsigned char*>(encoded.data()),
        static_cast<int>(encoded.size()));
    if (written < 0)
        return std::nullopt;
    out.resize(static_cast<std::size_t>(written) - padding);
    return out;
}

} // namespace cnetboot::framework::crypto
