
module;

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

module cnetboot.framework.security.secret_vault;

import std;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;

namespace cnetboot::security {
namespace {

using error_code = cnetboot::framework::error::error_code;

struct evp_ctx_deleter
{
    void operator()(EVP_CIPHER_CTX* ctx) const noexcept { EVP_CIPHER_CTX_free(ctx); }
};
using evp_ctx_ptr = std::unique_ptr<EVP_CIPHER_CTX, evp_ctx_deleter>;

[[nodiscard]] auto to_hex(std::span<const std::uint8_t> bytes) -> std::string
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

[[nodiscard]] auto from_hex(std::string_view hex) -> std::optional<std::vector<std::uint8_t>>
{
    if (hex.size() % 2 != 0)
        return std::nullopt;
    auto nibble = [](char ch) -> int
    {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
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

} // namespace

auto secret_vault::add_key(std::string key_id, std::span<const std::byte> key_bytes,
    bool make_primary) -> std::expected<void, std::string>
{
    if (key_id.empty() || key_id.contains(':'))
        return std::unexpected{"key_id must be non-empty and must not contain ':'"};
    if (key_bytes.size() != 32)
        return std::unexpected{"AES-256-GCM key must be exactly 32 bytes"};

    key_material mat{};
    for (std::size_t i = 0; i < 32; ++i)
        mat[i] = std::to_integer<std::uint8_t>(key_bytes[i]);

    std::unique_lock lock{mutex_};
    keys_[key_id] = mat;
    if (make_primary || primary_key_id_.empty())
        primary_key_id_ = std::move(key_id);
    return {};
}

auto secret_vault::add_passphrase_key(std::string key_id, std::string_view secret,
    bool make_primary) -> std::expected<void, std::string>
{
    if (secret.empty())
        return std::unexpected{"passphrase secret must not be empty"};
    std::array<std::byte, 32> derived{};
    SHA256(reinterpret_cast<const unsigned char*>(secret.data()), secret.size(),
        reinterpret_cast<unsigned char*>(derived.data()));
    return add_key(std::move(key_id), derived, make_primary);
}

auto secret_vault::seal(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view plaintext) const -> std::expected<std::string, error_code>
{
    std::string key_id;
    key_material key{};
    {
        std::shared_lock lock{mutex_};
        if (primary_key_id_.empty())
            return std::unexpected{error_code::system_internal_error};
        key_id = primary_key_id_;
        key = keys_.at(key_id);
    }

    std::array<std::uint8_t, 12> iv{};
    if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1)
        return std::unexpected{error_code::system_internal_error};

    evp_ctx_ptr ctx{EVP_CIPHER_CTX_new()};
    if (!ctx)
        return std::unexpected{error_code::system_internal_error};

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv.data()) != 1)
        return std::unexpected{error_code::system_internal_error};

    const auto aad = scope.tenant_id();
    int len = 0;
    if (!aad.empty() &&
        EVP_EncryptUpdate(ctx.get(), nullptr, &len,
            reinterpret_cast<const unsigned char*>(aad.data()),
            static_cast<int>(aad.size())) != 1)
        return std::unexpected{error_code::system_internal_error};

    std::vector<std::uint8_t> ciphertext(plaintext.size());
    int out_len = 0;
    if (!plaintext.empty() &&
        EVP_EncryptUpdate(ctx.get(), ciphertext.data(), &out_len,
            reinterpret_cast<const unsigned char*>(plaintext.data()),
            static_cast<int>(plaintext.size())) != 1)
        return std::unexpected{error_code::system_internal_error};

    int final_len = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), ciphertext.data() + out_len, &final_len) != 1)
        return std::unexpected{error_code::system_internal_error};
    ciphertext.resize(static_cast<std::size_t>(out_len + final_len));

    std::array<std::uint8_t, 16> tag{};
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag.size()), tag.data()) != 1)
        return std::unexpected{error_code::system_internal_error};

    return std::format("v1:{}:{}:{}:{}", key_id, to_hex(iv), to_hex(ciphertext), to_hex(tag));
}

auto secret_vault::unseal(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view envelope) const -> std::expected<std::string, error_code>
{
    // Parse "v1:<key_id>:<iv_hex>:<ct_hex>:<tag_hex>"
    std::array<std::string_view, 5> parts{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto pos = envelope.find(':', start);
        if (pos == std::string_view::npos)
            return std::unexpected{error_code::request_invalid_argument};
        parts[i] = envelope.substr(start, pos - start);
        start = pos + 1;
    }
    parts[4] = envelope.substr(start);
    if (parts[0] != "v1" || parts[1].empty())
        return std::unexpected{error_code::request_invalid_argument};

    key_material key{};
    {
        std::shared_lock lock{mutex_};
        const auto it = keys_.find(parts[1]);
        if (it == keys_.end())
            return std::unexpected{error_code::auth_forbidden};
        key = it->second;
    }

    const auto iv = from_hex(parts[2]);
    const auto ct = from_hex(parts[3]);
    const auto tag = from_hex(parts[4]);
    if (!iv || iv->size() != 12 || !ct || !tag || tag->size() != 16)
        return std::unexpected{error_code::request_invalid_argument};

    evp_ctx_ptr ctx{EVP_CIPHER_CTX_new()};
    if (!ctx)
        return std::unexpected{error_code::system_internal_error};

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv->size()), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv->data()) != 1)
        return std::unexpected{error_code::system_internal_error};

    const auto aad = scope.tenant_id();
    int len = 0;
    if (!aad.empty() &&
        EVP_DecryptUpdate(ctx.get(), nullptr, &len,
            reinterpret_cast<const unsigned char*>(aad.data()),
            static_cast<int>(aad.size())) != 1)
        return std::unexpected{error_code::system_internal_error};

    std::string plaintext(ct->size(), '\0');
    int out_len = 0;
    if (!ct->empty() &&
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plaintext.data()), &out_len,
            ct->data(), static_cast<int>(ct->size())) != 1)
        return std::unexpected{error_code::auth_forbidden};

    auto mutable_tag = *tag;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG,
            static_cast<int>(mutable_tag.size()), mutable_tag.data()) != 1)
        return std::unexpected{error_code::system_internal_error};

    int final_len = 0;
    if (EVP_DecryptFinal_ex(ctx.get(),
            reinterpret_cast<unsigned char*>(plaintext.data()) + out_len, &final_len) != 1)
        return std::unexpected{error_code::auth_forbidden};

    plaintext.resize(static_cast<std::size_t>(out_len + final_len));
    return plaintext;
}

auto secret_vault::rewrap(const cnetboot::framework::saas::tenant_scope& scope,
    std::string_view envelope) const -> std::expected<std::string, error_code>
{
    auto plain = unseal(scope, envelope);
    if (!plain)
        return std::unexpected{plain.error()};
    return seal(scope, *plain);
}

} // namespace cnetboot::security
