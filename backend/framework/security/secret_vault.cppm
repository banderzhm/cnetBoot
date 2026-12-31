
export module cnetboot.framework.security.secret_vault;

import std;
import cnetboot.framework.concurrency.published_state;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

export namespace cnetboot::security {

/**
 * @brief AES-256-GCM envelope vault with key rotation and tenant-bound AAD.
 *
 * Every ciphertext binds tenant_id as Additional Authenticated Data (AAD),
 * preventing cross-tenant ciphertext transplantation even with DB access.
 * Envelope format: "v1:<key_id>:<24-hex-iv>:<hex-ciphertext>:<32-hex-tag>"
 */
class secret_vault
{
public:
    /// Registers a 32-byte (256-bit) master key under key_id.
    [[nodiscard]] auto add_key(
        std::string key_id,
        std::span<const std::byte> key_bytes,
        bool make_primary = true) -> std::expected<void, std::string>;

    /// Derives a 32-byte key from a passphrase/env secret using SHA-256.
    [[nodiscard]] auto add_passphrase_key(
        std::string key_id,
        std::string_view secret,
        bool make_primary = true) -> std::expected<void, std::string>;

    [[nodiscard]] auto seal(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view plaintext) const
        -> std::expected<std::string, cnetboot::framework::error::error_code>;

    [[nodiscard]] auto unseal(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view envelope) const
        -> std::expected<std::string, cnetboot::framework::error::error_code>;

    /// Re-encrypts an older key_id envelope under the current primary key.
    [[nodiscard]] auto rewrap(
        const cnetboot::framework::saas::tenant_scope& scope,
        std::string_view envelope) const
        -> std::expected<std::string, cnetboot::framework::error::error_code>;

private:
    using key_material = std::array<std::uint8_t, 32>;

    struct key_ring
    {
        std::map<std::string, key_material, std::less<>> keys;
        std::string primary;
    };
    cnetboot::framework::concurrency::published_state<key_ring> ring_;
};

} // namespace cnetboot::security
