module;

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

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
    {"TRADE_SUCCESS", payment_fact_kind::payment_succeeded},
    {"TRADE_FINISHED", payment_fact_kind::payment_succeeded},
    {"REFUND_SUCCESS", payment_fact_kind::refund_succeeded},
    {"TRADE_CLOSED", payment_fact_kind::payment_failed},
});

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::crypto::base64_decode;
using cnetboot::framework::crypto::base64_encode;
struct bio_deleter
{
    void operator()(BIO* b) const noexcept
    {
        BIO_free(b);
    }
};
struct pkey_deleter
{
    void operator()(EVP_PKEY* k) const noexcept
    {
        EVP_PKEY_free(k);
    }
};
struct md_ctx_deleter
{
    void operator()(EVP_MD_CTX* c) const noexcept
    {
        EVP_MD_CTX_free(c);
    }
};
using bio_ptr = std::unique_ptr<BIO, bio_deleter>;
using pkey_ptr = std::unique_ptr<EVP_PKEY, pkey_deleter>;
using md_ctx_ptr = std::unique_ptr<EVP_MD_CTX, md_ctx_deleter>;
[[nodiscard]] auto verify_rsa_sha256(
    std::string_view public_key_pem,
    std::string_view content,
    std::string_view signature_b64) -> bool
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

} // namespace

auto sign_alipay_rsa2(std::string_view private_key_pem, std::string_view content)
    -> std::expected<std::string, std::string>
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

alipay_payment_rail::alipay_payment_rail(alipay_rail_config config) noexcept
    : config_{std::move(config)}
{}

auto alipay_payment_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    const auto trade_no = std::format(
        "ali_{}_{}",
        req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = std::string{name()},
        .external_payment_id = trade_no,
        .checkout_url = std::format(
            "{}?app_id={}&out_trade_no={}",
            config_.gateway_url,
            config_.app_id,
            req.invoice_id),
    };
}

auto alipay_payment_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    co_return refund_receipt{
        .external_refund_id = std::format(
            "ali_ref_{}_{}",
            cmd.refund_id,
            sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto alipay_payment_rail::verify_and_parse_webhook(
    const header_table& headers,
    std::string_view body,
    std::int64_t now_sec) const -> std::expected<payment_fact, error_code>
{
    const auto sig = find_header(headers, webhook_headers::alipay_signature);
    if (sig.empty() || config_.alipay_public_key_pem.empty())
        return std::unexpected{error_code::auth_token_invalid};
    if (!verify_rsa_sha256(config_.alipay_public_key_pem, body, sig))
        return std::unexpected{error_code::auth_token_invalid};

    const auto doc = cnetmod::json::parse_document(body);
    if (!doc || !doc->is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto status = cnetmod::json::value_or(*doc, "trade_status", std::string{});
    const auto kind = webhook_events.lookup(status);
    if (!kind)
        return std::unexpected{kind.error()};

    return payment_fact{
        .rail_name = std::string{name()},
        .provider_event_id = cnetmod::json::value_or(*doc, "notify_id", std::string{}),
        .kind = *kind,
        .invoice_id = cnetmod::json::value_or(*doc, "out_trade_no", std::string{}),
        .refund_id = cnetmod::json::value_or(*doc, "out_request_no", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*doc, "trade_no", std::string{}),
        .amount =
            {
                .minor = cnetmod::json::value_or(*doc, "total_amount_fen", std::int64_t{0}),
                .currency = "CNY",
            },
        .occurred_at_ms = (now_sec > 0 ? now_sec : cnetboot::framework::now_sec()) * 1000,
    };
}

auto alipay_payment_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

} // namespace cnetboot::billing
