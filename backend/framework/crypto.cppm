/**
 * @brief Unified BoringSSL-backed cryptographic primitives (SHA-256, HMAC-SHA256, Base64).
 */
export module cnetboot.framework.crypto;

import std;

export namespace cnetboot::framework::crypto {

[[nodiscard]] auto sha256_bytes(std::span<const std::byte> data)
    -> std::array<std::uint8_t, 32>;

[[nodiscard]] auto sha256_bytes(std::string_view text)
    -> std::array<std::uint8_t, 32>;

[[nodiscard]] auto sha256_hex(std::span<const std::byte> data) -> std::string;

[[nodiscard]] auto sha256_hex(std::string_view text) -> std::string;

[[nodiscard]] auto hmac_sha256(std::span<const std::uint8_t> key,
    std::string_view data) -> std::array<std::uint8_t, 32>;

[[nodiscard]] auto hmac_sha256(std::string_view key, std::string_view data)
    -> std::array<std::uint8_t, 32>;

[[nodiscard]] auto hmac_sha256_hex(std::string_view key, std::string_view data)
    -> std::string;

[[nodiscard]] auto base64_encode(std::span<const std::uint8_t> bytes) -> std::string;

[[nodiscard]] auto base64_decode(std::string_view encoded)
    -> std::optional<std::vector<std::uint8_t>>;

} // namespace cnetboot::framework::crypto
