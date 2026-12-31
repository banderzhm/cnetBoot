module;

#include <openssl/evp.h>

module cnetboot.billing.service.payment_rails;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.crypto;
import cnetboot.framework.encoding;
import cnetboot.framework.error;
import cnetboot.framework.time;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

constexpr detail::payment_events webhook_events({
    {"TRANSACTION.SUCCESS", payment_fact_kind::payment_succeeded},
    {"REFUND.SUCCESS", payment_fact_kind::refund_succeeded},
    {"REFUND.ABNORMAL", payment_fact_kind::refund_failed},
    {"REFUND.CLOSED", payment_fact_kind::refund_failed},
});

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::crypto::base64_decode;
using cnetboot::framework::crypto::base64_encode;
struct cipher_ctx_deleter
{
    void operator()(EVP_CIPHER_CTX* c) const noexcept
    {
        EVP_CIPHER_CTX_free(c);
    }
};
using cipher_ctx_ptr = std::unique_ptr<EVP_CIPHER_CTX, cipher_ctx_deleter>;
[[nodiscard]] auto decrypt_aes_256_gcm_b64(
    std::string_view key_32,
    std::string_view nonce_12,
    std::string_view aad,
    std::string_view ciphertext_b64) -> std::optional<std::string>
{
    if (key_32.size() != 32 || nonce_12.size() != 12)
        return std::nullopt;
    const auto raw = base64_decode(ciphertext_b64);
    if (!raw || raw->size() < 16)
        return std::nullopt;

    const std::size_t ct_len = raw->size() - 16;
    const unsigned char* ct = raw->data();
    const unsigned char* tag = raw->data() + ct_len;

    cipher_ctx_ptr ctx{EVP_CIPHER_CTX_new()};
    if (!ctx)
        return std::nullopt;
    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_DecryptInit_ex(
            ctx.get(),
            nullptr,
            nullptr,
            reinterpret_cast<const unsigned char*>(key_32.data()),
            reinterpret_cast<const unsigned char*>(nonce_12.data())) != 1)
        return std::nullopt;

    int len = 0;
    if (!aad.empty() &&
        EVP_DecryptUpdate(
            ctx.get(),
            nullptr,
            &len,
            reinterpret_cast<const unsigned char*>(aad.data()),
            static_cast<int>(aad.size())) != 1)
        return std::nullopt;

    std::string plain(ct_len, '\0');
    int out_len = 0;
    if (ct_len > 0 &&
        EVP_DecryptUpdate(
            ctx.get(),
            reinterpret_cast<unsigned char*>(plain.data()),
            &out_len,
            ct,
            static_cast<int>(ct_len)) != 1)
        return std::nullopt;

    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, 16, const_cast<unsigned char*>(tag)) != 1)
        return std::nullopt;

    int final_len = 0;
    if (EVP_DecryptFinal_ex(
            ctx.get(),
            reinterpret_cast<unsigned char*>(plain.data()) + out_len,
            &final_len) != 1)
        return std::nullopt;
    plain.resize(static_cast<std::size_t>(out_len + final_len));
    return plain;
}

} // namespace

auto encrypt_wechat_v3_resource(
    std::string_view api_v3_key,
    std::string_view nonce_12,
    std::string_view associated_data,
    std::string_view plaintext) -> std::expected<std::string, std::string>
{
    if (api_v3_key.size() != 32 || nonce_12.size() != 12)
        return std::unexpected{"WeChat Pay v3 requires 32-byte key and 12-byte nonce"};
    cipher_ctx_ptr ctx{EVP_CIPHER_CTX_new()};
    if (!ctx)
        return std::unexpected{"failed to allocate EVP_CIPHER_CTX"};
    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_EncryptInit_ex(
            ctx.get(),
            nullptr,
            nullptr,
            reinterpret_cast<const unsigned char*>(api_v3_key.data()),
            reinterpret_cast<const unsigned char*>(nonce_12.data())) != 1)
        return std::unexpected{"AEAD_AES_256_GCM init failed"};

    int len = 0;
    if (!associated_data.empty() &&
        EVP_EncryptUpdate(
            ctx.get(),
            nullptr,
            &len,
            reinterpret_cast<const unsigned char*>(associated_data.data()),
            static_cast<int>(associated_data.size())) != 1)
        return std::unexpected{"AEAD AAD update failed"};

    std::vector<std::uint8_t> out(plaintext.size() + 16);
    int out_len = 0;
    if (!plaintext.empty() &&
        EVP_EncryptUpdate(
            ctx.get(),
            out.data(),
            &out_len,
            reinterpret_cast<const unsigned char*>(plaintext.data()),
            static_cast<int>(plaintext.size())) != 1)
        return std::unexpected{"AEAD encrypt update failed"};
    int final_len = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), out.data() + out_len, &final_len) != 1)
        return std::unexpected{"AEAD encrypt final failed"};
    const auto ct_len = static_cast<std::size_t>(out_len + final_len);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, 16, out.data() + ct_len) != 1)
        return std::unexpected{"AEAD get tag failed"};
    out.resize(ct_len + 16);
    return base64_encode(out);
}

wechat_pay_v3_rail::wechat_pay_v3_rail(wechat_pay_v3_config config) noexcept
    : config_{std::move(config)}
{}

auto wechat_pay_v3_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(
            cnetmod::json::object({
                {"appid", config_.app_id},
                {"mchid", config_.mch_id},
                {"description", req.description},
                {"out_trade_no", req.invoice_id},
                {"notify_url", req.notify_url},
                {"amount",
                    cnetmod::json::object({
                        {"total", req.amount.minor},
                        {"currency", req.amount.currency},
                    })},
            }))
                              .value_or("{}");
        const auto resp = co_await config_.transport(
            gateway_http_request{
                .method = "POST",
                .url = std::format("{}/pay/transactions/native", config_.api_base_url),
                .headers = {{"Content-Type", "application/json"}},
                .body = body,
            });
        if (!resp || !resp->successful())
            co_return std::unexpected{resp ? resp->body : resp.error()};
        const auto doc = cnetmod::json::parse_document(resp->body);
        if (!doc || !doc->is_object())
            co_return std::unexpected{"invalid wechat pay checkout response"};
        co_return checkout_session{
            .rail_name = std::string{name()},
            .external_payment_id = req.invoice_id,
            .qr_code_url = cnetmod::json::value_or(*doc, "code_url", std::string{}),
        };
    }

    const auto prepay_id = std::format(
        "wx_{}_{}",
        req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = std::string{name()},
        .external_payment_id = prepay_id,
        .qr_code_url = std::format("{}{}", config_.native_pay_prefix, prepay_id),
    };
}

auto wechat_pay_v3_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    co_return refund_receipt{
        .external_refund_id = std::format(
            "wx_ref_{}_{}",
            cmd.refund_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto wechat_pay_v3_rail::verify_and_parse_webhook(
    const header_table&,
    std::string_view body,
    std::int64_t now_sec) const -> std::expected<payment_fact, error_code>
{
    const auto envelope = cnetmod::json::parse_document(body);
    if (!envelope || !envelope->is_object() || !envelope->contains("resource") ||
        !(*envelope)["resource"].is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto event_id = cnetmod::json::value_or(*envelope, "id", std::string{});
    const auto event_type = cnetmod::json::value_or(*envelope, "event_type", std::string{});
    const auto& res = (*envelope)["resource"];
    const auto nonce = cnetmod::json::value_or(res, "nonce", std::string{});
    const auto aad = cnetmod::json::value_or(res, "associated_data", std::string{});
    const auto ciphertext = cnetmod::json::value_or(res, "ciphertext", std::string{});

    const auto decrypted = decrypt_aes_256_gcm_b64(config_.api_v3_key, nonce, aad, ciphertext);
    if (!decrypted)
        return std::unexpected{error_code::auth_token_invalid};

    const auto payload = cnetmod::json::parse_document(*decrypted);
    if (!payload || !payload->is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto kind = webhook_events.lookup(event_type);
    if (!kind)
        return std::unexpected{kind.error()};

    return payment_fact{
        .rail_name = std::string{name()},
        .provider_event_id = event_id,
        .kind = *kind,
        .invoice_id = cnetmod::json::value_or(*payload, "out_trade_no", std::string{}),
        .refund_id = cnetmod::json::value_or(*payload, "out_refund_no", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*payload, "transaction_id", std::string{}),
        .external_refund_id = cnetmod::json::value_or(*payload, "refund_id", std::string{}),
        .amount =
            {
                .minor = cnetmod::json::value_or(*payload, "total_fen", std::int64_t{0}),
                .currency = "CNY",
            },
        .occurred_at_ms = (now_sec > 0 ? now_sec : cnetboot::framework::now_sec()) * 1000,
    };
}

auto wechat_pay_v3_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

} // namespace cnetboot::billing
