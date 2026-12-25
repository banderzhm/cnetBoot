
module;

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>

module cnetboot.billing.service.payment_rails;

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetboot.framework.error;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;

namespace cnetboot::billing {
namespace {

using error_code = cnetboot::framework::error::error_code;

struct bio_deleter { void operator()(BIO* b) const noexcept { BIO_free(b); } };
struct pkey_deleter { void operator()(EVP_PKEY* k) const noexcept { EVP_PKEY_free(k); } };
struct md_ctx_deleter { void operator()(EVP_MD_CTX* c) const noexcept { EVP_MD_CTX_free(c); } };
struct cipher_ctx_deleter { void operator()(EVP_CIPHER_CTX* c) const noexcept { EVP_CIPHER_CTX_free(c); } };

using bio_ptr = std::unique_ptr<BIO, bio_deleter>;
using pkey_ptr = std::unique_ptr<EVP_PKEY, pkey_deleter>;
using md_ctx_ptr = std::unique_ptr<EVP_MD_CTX, md_ctx_deleter>;
using cipher_ctx_ptr = std::unique_ptr<EVP_CIPHER_CTX, cipher_ctx_deleter>;

[[nodiscard]] auto now_sec_clock() noexcept -> std::int64_t
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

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

[[nodiscard]] auto constant_time_equal(std::string_view a, std::string_view b) noexcept -> bool
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

[[nodiscard]] auto base64_encode(std::span<const std::uint8_t> bytes) -> std::string
{
    if (bytes.empty())
        return {};
    std::string out(((bytes.size() + 2) / 3) * 4, '\0');
    const int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(out.data()),
        bytes.data(), static_cast<int>(bytes.size()));
    if (written < 0)
        return {};
    out.resize(static_cast<std::size_t>(written));
    return out;
}

[[nodiscard]] auto base64_decode(std::string_view b64) -> std::optional<std::vector<std::uint8_t>>
{
    if (b64.empty())
        return std::vector<std::uint8_t>{};
    if (b64.size() % 4 != 0)
        return std::nullopt;
    std::size_t padding = 0;
    if (b64.ends_with("==")) padding = 2;
    else if (b64.ends_with("=")) padding = 1;

    std::vector<std::uint8_t> out((b64.size() / 4) * 3);
    const int written = EVP_DecodeBlock(
        out.data(),
        reinterpret_cast<const unsigned char*>(b64.data()),
        static_cast<int>(b64.size()));
    if (written < 0)
        return std::nullopt;
    const auto final_len = static_cast<std::size_t>(written) - padding;
    out.resize(final_len);
    return out;
}

[[nodiscard]] auto find_header(const header_table& headers, std::string_view target)
    -> std::string_view
{
    for (const auto& [k, v] : headers)
    {
        if (k.size() != target.size())
            continue;
        bool eq = true;
        for (std::size_t i = 0; i < k.size(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(k[i])) !=
                std::tolower(static_cast<unsigned char>(target[i])))
            {
                eq = false;
                break;
            }
        }
        if (eq)
            return v;
    }
    return {};
}

[[nodiscard]] auto hmac_sha256_hex(std::string_view key, std::string_view data) -> std::string
{
    std::array<std::uint8_t, 32> mac{};
    unsigned int mac_len = 0;
    HMAC(EVP_sha256(),
        key.data(), static_cast<int>(key.size()),
        reinterpret_cast<const unsigned char*>(data.data()), data.size(),
        mac.data(), &mac_len);
    return to_hex(std::span<const std::uint8_t>{mac.data(), mac_len});
}

[[nodiscard]] auto verify_rsa_sha256(std::string_view public_key_pem,
    std::string_view content, std::string_view signature_b64) -> bool
{
    const auto sig = base64_decode(signature_b64);
    if (!sig || sig->empty())
        return false;
    bio_ptr bio{BIO_new_mem_buf(public_key_pem.data(), static_cast<int>(public_key_pem.size()))};
    if (!bio)
        return false;
    pkey_ptr pkey{PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr)};
    if (!pkey)
        return false;
    md_ctx_ptr ctx{EVP_MD_CTX_new()};
    if (!ctx)
        return false;
    if (EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1)
        return false;
    if (EVP_DigestVerifyUpdate(ctx.get(), content.data(), content.size()) != 1)
        return false;
    return EVP_DigestVerifyFinal(ctx.get(), sig->data(), sig->size()) == 1;
}

[[nodiscard]] auto decrypt_aes_256_gcm_b64(std::string_view key_32,
    std::string_view nonce_12, std::string_view aad, std::string_view ciphertext_b64)
    -> std::optional<std::string>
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
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr,
            reinterpret_cast<const unsigned char*>(key_32.data()),
            reinterpret_cast<const unsigned char*>(nonce_12.data())) != 1)
        return std::nullopt;

    int len = 0;
    if (!aad.empty() &&
        EVP_DecryptUpdate(ctx.get(), nullptr, &len,
            reinterpret_cast<const unsigned char*>(aad.data()),
            static_cast<int>(aad.size())) != 1)
        return std::nullopt;

    std::string plain(ct_len, '\0');
    int out_len = 0;
    if (ct_len > 0 &&
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()),
            &out_len, ct, static_cast<int>(ct_len)) != 1)
        return std::nullopt;

    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, 16,
            const_cast<unsigned char*>(tag)) != 1)
        return std::nullopt;

    int final_len = 0;
    if (EVP_DecryptFinal_ex(ctx.get(),
            reinterpret_cast<unsigned char*>(plain.data()) + out_len, &final_len) != 1)
        return std::nullopt;
    plain.resize(static_cast<std::size_t>(out_len + final_len));
    return plain;
}

} // namespace

// --- Public cryptographic helpers ---

auto sign_stripe_webhook(std::string_view webhook_secret,
    std::int64_t timestamp_sec, std::string_view payload) -> std::string
{
    const auto signed_payload = std::format("{}.{}", timestamp_sec, payload);
    return std::format("t={},v1={}", timestamp_sec,
        hmac_sha256_hex(webhook_secret, signed_payload));
}

auto sign_alipay_rsa2(std::string_view private_key_pem,
    std::string_view content) -> std::expected<std::string, std::string>
{
    bio_ptr bio{BIO_new_mem_buf(private_key_pem.data(), static_cast<int>(private_key_pem.size()))};
    if (!bio)
        return std::unexpected{"failed to create PEM BIO"};
    pkey_ptr pkey{PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr)};
    if (!pkey)
        return std::unexpected{"failed to parse RSA private key PEM"};
    md_ctx_ptr ctx{EVP_MD_CTX_new()};
    if (!ctx)
        return std::unexpected{"failed to allocate EVP_MD_CTX"};
    std::size_t sig_len = 0;
    if (EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1 ||
        EVP_DigestSignUpdate(ctx.get(), content.data(), content.size()) != 1 ||
        EVP_DigestSignFinal(ctx.get(), nullptr, &sig_len) != 1)
        return std::unexpected{"RSA2 digest sign init failed"};
    std::vector<std::uint8_t> sig(sig_len);
    if (EVP_DigestSignFinal(ctx.get(), sig.data(), &sig_len) != 1)
        return std::unexpected{"RSA2 digest sign final failed"};
    sig.resize(sig_len);
    return base64_encode(sig);
}

auto encrypt_wechat_v3_resource(std::string_view api_v3_key,
    std::string_view nonce_12, std::string_view associated_data,
    std::string_view plaintext) -> std::expected<std::string, std::string>
{
    if (api_v3_key.size() != 32 || nonce_12.size() != 12)
        return std::unexpected{"WeChat Pay v3 requires 32-byte key and 12-byte nonce"};
    cipher_ctx_ptr ctx{EVP_CIPHER_CTX_new()};
    if (!ctx)
        return std::unexpected{"failed to allocate EVP_CIPHER_CTX"};
    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr,
            reinterpret_cast<const unsigned char*>(api_v3_key.data()),
            reinterpret_cast<const unsigned char*>(nonce_12.data())) != 1)
        return std::unexpected{"AEAD_AES_256_GCM init failed"};

    int len = 0;
    if (!associated_data.empty() &&
        EVP_EncryptUpdate(ctx.get(), nullptr, &len,
            reinterpret_cast<const unsigned char*>(associated_data.data()),
            static_cast<int>(associated_data.size())) != 1)
        return std::unexpected{"AEAD AAD update failed"};

    std::vector<std::uint8_t> out(plaintext.size() + 16);
    int out_len = 0;
    if (!plaintext.empty() &&
        EVP_EncryptUpdate(ctx.get(), out.data(), &out_len,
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

// --- Stripe Rail ---

stripe_payment_rail::stripe_payment_rail(stripe_rail_config config) noexcept
    : config_{std::move(config)}
{
}

auto stripe_payment_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(cnetmod::json::object({
            {"invoice_id", req.invoice_id},
            {"tenant_id", req.tenant_id},
            {"amount_minor", req.amount.minor},
            {"currency", req.amount.currency},
            {"success_url", req.return_url},
        })).value_or("{}");
        const auto resp = co_await config_.transport(gateway_http_request{
            .method = "POST",
            .url = std::format("{}/checkout/sessions", config_.api_base_url),
            .headers = {
                {"Authorization", std::format("Bearer {}", config_.api_key)},
                {"Idempotency-Key", req.idempotency_key},
                {"Content-Type", "application/json"},
            },
            .body = body,
        });
        if (!resp || resp->status_code < 200 || resp->status_code >= 300)
            co_return std::unexpected{resp ? resp->body : resp.error()};
        const auto doc = cnetmod::json::parse_document(resp->body);
        if (!doc || !doc->is_object())
            co_return std::unexpected{"invalid stripe checkout response"};
        co_return checkout_session{
            .rail_name = "stripe",
            .external_payment_id = cnetmod::json::value_or(*doc, "id", std::string{}),
            .checkout_url = cnetmod::json::value_or(*doc, "url", std::string{}),
        };
    }

    const auto id = std::format("cs_live_{}_{}", req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = "stripe",
        .external_payment_id = id,
        .checkout_url = std::format("{}/{}", config_.checkout_base_url, id),
    };
}

auto stripe_payment_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(cnetmod::json::object({
            {"payment_intent", cmd.external_payment_id},
            {"amount", cmd.amount.minor},
            {"reason", cmd.reason},
        })).value_or("{}");
        const auto resp = co_await config_.transport(gateway_http_request{
            .method = "POST",
            .url = std::format("{}/refunds", config_.api_base_url),
            .headers = {
                {"Authorization", std::format("Bearer {}", config_.api_key)},
                {"Idempotency-Key", cmd.idempotency_key},
                {"Content-Type", "application/json"},
            },
            .body = body,
        });
        if (!resp || resp->status_code < 200 || resp->status_code >= 300)
            co_return std::unexpected{resp ? resp->body : resp.error()};
        const auto doc = cnetmod::json::parse_document(resp->body);
        if (!doc || !doc->is_object())
            co_return std::unexpected{"invalid stripe refund response"};
        co_return refund_receipt{
            .external_refund_id = cnetmod::json::value_or(*doc, "id", std::string{}),
            .settled_immediately = cnetmod::json::value_or(*doc, "status", std::string{}) == "succeeded",
        };
    }

    co_return refund_receipt{
        .external_refund_id = std::format("re_{}_{}", cmd.refund_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto stripe_payment_rail::verify_and_parse_webhook(const header_table& headers,
    std::string_view body, std::int64_t now_sec) const
    -> std::expected<payment_fact, error_code>
{
    const auto sig_header = find_header(headers, "Stripe-Signature");
    if (sig_header.empty() || config_.webhook_secret.empty())
        return std::unexpected{error_code::auth_token_invalid};

    std::int64_t ts = 0;
    std::string_view v1;
    std::size_t pos = 0;
    while (pos < sig_header.size())
    {
        const auto comma = sig_header.find(',', pos);
        const auto part = sig_header.substr(pos, comma == std::string_view::npos ? sig_header.size() - pos : comma - pos);
        if (part.starts_with("t="))
        {
            const auto raw_ts = part.substr(2);
            (void)std::from_chars(raw_ts.data(), raw_ts.data() + raw_ts.size(), ts);
        }
        else if (part.starts_with("v1="))
        {
            v1 = part.substr(3);
        }
        if (comma == std::string_view::npos)
            break;
        pos = comma + 1;
    }

    const auto effective_now = now_sec > 0 ? now_sec : now_sec_clock();
    if (ts <= 0 || v1.empty() || std::abs(effective_now - ts) > config_.tolerance_seconds)
        return std::unexpected{error_code::auth_token_expired};

    const auto expected_hex = hmac_sha256_hex(config_.webhook_secret,
        std::format("{}.{}", ts, body));
    if (!constant_time_equal(expected_hex, v1))
        return std::unexpected{error_code::auth_token_invalid};

    const auto doc = cnetmod::json::parse_document(body);
    if (!doc || !doc->is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto type = cnetmod::json::value_or(*doc, "type", std::string{});
    payment_fact fact{
        .rail_name = "stripe",
        .provider_event_id = cnetmod::json::value_or(*doc, "id", std::string{}),
        .invoice_id = cnetmod::json::value_or(*doc, "invoice_id", std::string{}),
        .refund_id = cnetmod::json::value_or(*doc, "refund_id", std::string{}),
        .subscription_id = cnetmod::json::value_or(*doc, "subscription_id", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*doc, "payment_intent", std::string{}),
        .external_refund_id = cnetmod::json::value_or(*doc, "external_refund_id", std::string{}),
        .amount = {
            .minor = cnetmod::json::value_or(*doc, "amount_minor", std::int64_t{0}),
            .currency = cnetmod::json::value_or(*doc, "currency", std::string{"USD"}),
        },
        .occurred_at_ms = ts * 1000,
    };

    if (type == "checkout.session.completed" || type == "payment_intent.succeeded")
        fact.kind = payment_fact_kind::payment_succeeded;
    else if (type == "invoice.paid")
        fact.kind = payment_fact_kind::subscription_renewed;
    else if (type == "charge.refunded")
        fact.kind = payment_fact_kind::refund_succeeded;
    else if (type == "customer.subscription.deleted")
        fact.kind = payment_fact_kind::subscription_canceled;
    else
        return std::unexpected{error_code::request_invalid_argument};

    return fact;
}

auto stripe_payment_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

// --- Alipay RSA2 Rail ---

alipay_payment_rail::alipay_payment_rail(alipay_rail_config config) noexcept
    : config_{std::move(config)}
{
}

auto alipay_payment_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    const auto trade_no = std::format("ali_{}_{}", req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = "alipay",
        .external_payment_id = trade_no,
        .checkout_url = std::format("{}?app_id={}&out_trade_no={}",
            config_.gateway_url, config_.app_id, req.invoice_id),
    };
}

auto alipay_payment_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    co_return refund_receipt{
        .external_refund_id = std::format("ali_ref_{}_{}", cmd.refund_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto alipay_payment_rail::verify_and_parse_webhook(const header_table& headers,
    std::string_view body, std::int64_t now_sec) const
    -> std::expected<payment_fact, error_code>
{
    const auto sig = find_header(headers, "X-Alipay-Signature");
    if (sig.empty() || config_.alipay_public_key_pem.empty())
        return std::unexpected{error_code::auth_token_invalid};
    if (!verify_rsa_sha256(config_.alipay_public_key_pem, body, sig))
        return std::unexpected{error_code::auth_token_invalid};

    const auto doc = cnetmod::json::parse_document(body);
    if (!doc || !doc->is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto status = cnetmod::json::value_or(*doc, "trade_status", std::string{});
    payment_fact fact{
        .rail_name = "alipay",
        .provider_event_id = cnetmod::json::value_or(*doc, "notify_id", std::string{}),
        .invoice_id = cnetmod::json::value_or(*doc, "out_trade_no", std::string{}),
        .refund_id = cnetmod::json::value_or(*doc, "out_request_no", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*doc, "trade_no", std::string{}),
        .amount = {
            .minor = cnetmod::json::value_or(*doc, "total_amount_fen", std::int64_t{0}),
            .currency = "CNY",
        },
        .occurred_at_ms = (now_sec > 0 ? now_sec : now_sec_clock()) * 1000,
    };

    if (status == "TRADE_SUCCESS" || status == "TRADE_FINISHED")
        fact.kind = payment_fact_kind::payment_succeeded;
    else if (status == "REFUND_SUCCESS")
        fact.kind = payment_fact_kind::refund_succeeded;
    else if (status == "TRADE_CLOSED")
        fact.kind = payment_fact_kind::payment_failed;
    else
        return std::unexpected{error_code::request_invalid_argument};

    return fact;
}

auto alipay_payment_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

// --- WeChat Pay v3 AEAD_AES_256_GCM Rail ---

wechat_pay_v3_rail::wechat_pay_v3_rail(wechat_pay_v3_config config) noexcept
    : config_{std::move(config)}
{
}

auto wechat_pay_v3_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(cnetmod::json::object({
            {"appid", config_.app_id},
            {"mchid", config_.mch_id},
            {"description", req.description},
            {"out_trade_no", req.invoice_id},
            {"notify_url", req.notify_url},
            {"amount", cnetmod::json::object({
                {"total", req.amount.minor},
                {"currency", req.amount.currency},
            })},
        })).value_or("{}");
        const auto resp = co_await config_.transport(gateway_http_request{
            .method = "POST",
            .url = std::format("{}/pay/transactions/native", config_.api_base_url),
            .headers = {{"Content-Type", "application/json"}},
            .body = body,
        });
        if (!resp || resp->status_code < 200 || resp->status_code >= 300)
            co_return std::unexpected{resp ? resp->body : resp.error()};
        const auto doc = cnetmod::json::parse_document(resp->body);
        if (!doc || !doc->is_object())
            co_return std::unexpected{"invalid wechat pay checkout response"};
        co_return checkout_session{
            .rail_name = "wechat_pay",
            .external_payment_id = req.invoice_id,
            .qr_code_url = cnetmod::json::value_or(*doc, "code_url", std::string{}),
        };
    }

    const auto prepay_id = std::format("wx_{}_{}", req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = "wechat_pay",
        .external_payment_id = prepay_id,
        .qr_code_url = std::format("{}{}", config_.native_pay_prefix, prepay_id),
    };
}

auto wechat_pay_v3_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    co_return refund_receipt{
        .external_refund_id = std::format("wx_ref_{}_{}", cmd.refund_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto wechat_pay_v3_rail::verify_and_parse_webhook(const header_table&,
    std::string_view body, std::int64_t now_sec) const
    -> std::expected<payment_fact, error_code>
{
    const auto envelope = cnetmod::json::parse_document(body);
    if (!envelope || !envelope->is_object() ||
        !envelope->contains("resource") || !(*envelope)["resource"].is_object())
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

    payment_fact fact{
        .rail_name = "wechat_pay",
        .provider_event_id = event_id,
        .invoice_id = cnetmod::json::value_or(*payload, "out_trade_no", std::string{}),
        .refund_id = cnetmod::json::value_or(*payload, "out_refund_no", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*payload, "transaction_id", std::string{}),
        .external_refund_id = cnetmod::json::value_or(*payload, "refund_id", std::string{}),
        .amount = {
            .minor = cnetmod::json::value_or(*payload, "total_fen", std::int64_t{0}),
            .currency = "CNY",
        },
        .occurred_at_ms = (now_sec > 0 ? now_sec : now_sec_clock()) * 1000,
    };

    if (event_type == "TRANSACTION.SUCCESS")
        fact.kind = payment_fact_kind::payment_succeeded;
    else if (event_type == "REFUND.SUCCESS")
        fact.kind = payment_fact_kind::refund_succeeded;
    else if (event_type == "REFUND.ABNORMAL" || event_type == "REFUND.CLOSED")
        fact.kind = payment_fact_kind::refund_failed;
    else
        return std::unexpected{error_code::request_invalid_argument};

    return fact;
}

auto wechat_pay_v3_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

} // namespace cnetboot::billing
