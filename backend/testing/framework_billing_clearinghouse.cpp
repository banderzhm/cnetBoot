
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

import std;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.event_spine;
import cnetboot.framework.billing.money_ledger;
import cnetboot.framework.billing.payment_rail;
import cnetboot.framework.billing.payment_rails;
import cnetboot.framework.billing.settlement_engine;
import cnetboot.framework.web.openapi;
import cnetboot.framework.web.billing_routes;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace billing = cnetboot::framework::billing;
namespace web = cnetboot::framework::web;

class checklist
{
public:
    void check(bool condition, std::string_view label)
    {
        ++total_;
        if (!condition)
            failures_.emplace_back(label);
    }

    [[nodiscard]] auto report() const -> int
    {
        for (const auto& name : failures_)
            std::println("  FAILED: {}", name);
        std::println("framework_billing_clearinghouse: {} checks, {} failures",
            total_, failures_.size());
        return failures_.empty() ? 0 : 1;
    }

private:
    int total_{};
    std::vector<std::string> failures_;
};

struct rsa_keypair_pem
{
    std::string private_pem;
    std::string public_pem;
};

[[nodiscard]] auto generate_rsa2048_pem() -> rsa_keypair_pem
{
    EVP_PKEY* raw_pkey = nullptr;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);
    EVP_PKEY_keygen(ctx, &raw_pkey);
    EVP_PKEY_CTX_free(ctx);

    BIO* priv_bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(priv_bio, raw_pkey, nullptr, nullptr, 0, nullptr, nullptr);
    char* priv_data = nullptr;
    const long priv_len = BIO_get_mem_data(priv_bio, &priv_data);
    std::string priv_pem(priv_data, static_cast<std::size_t>(priv_len));
    BIO_free(priv_bio);

    BIO* pub_bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PUBKEY(pub_bio, raw_pkey);
    char* pub_data = nullptr;
    const long pub_len = BIO_get_mem_data(pub_bio, &pub_data);
    std::string pub_pem(pub_data, static_cast<std::size_t>(pub_len));
    BIO_free(pub_bio);

    EVP_PKEY_free(raw_pkey);
    return {.private_pem = std::move(priv_pem), .public_pem = std::move(pub_pem)};
}

class pull_reconcile_rail final : public billing::payment_rail
{
public:
    std::optional<billing::payment_fact> next_poll;

    auto name() const noexcept -> std::string_view override { return "poll_mock"; }

    auto create_checkout(const billing::checkout_request& req)
        -> cnetmod::task<std::expected<billing::checkout_session, std::string>> override
    {
        co_return billing::checkout_session{
            .rail_name = "poll_mock",
            .external_payment_id = "ext_" + req.invoice_id,
            .checkout_url = "https://pay.test/" + req.invoice_id,
        };
    }

    auto create_refund(const billing::refund_command&)
        -> cnetmod::task<std::expected<billing::refund_receipt, std::string>> override
    {
        co_return billing::refund_receipt{.external_refund_id = "ext_ref", .settled_immediately = true};
    }

    auto verify_and_parse_webhook(const billing::header_table&, std::string_view, std::int64_t) const
        -> std::expected<billing::payment_fact, error_code> override
    {
        return std::unexpected{error_code::request_invalid_argument};
    }

    auto query_status(std::string_view, std::string_view)
        -> cnetmod::task<std::expected<std::optional<billing::payment_fact>, std::string>> override
    {
        co_return next_poll;
    }
};

void check_all_three_rails_and_settlement(checklist& expect)
{
    const auto rsa = generate_rsa2048_pem();
    const std::string wx_v3_key = "0123456789abcdef0123456789abcdef"; // 32 bytes
    const std::string stripe_secret = "whsec_stripe_live_test_secret";

    auto rails = std::make_shared<billing::payment_rail_registry>();
    auto alipay = std::make_shared<billing::alipay_payment_rail>(billing::alipay_rail_config{
        .app_id = "20260001",
        .alipay_public_key_pem = rsa.public_pem,
    });
    auto wechat = std::make_shared<billing::wechat_pay_v3_rail>(billing::wechat_pay_v3_config{
        .mch_id = "19000001",
        .api_v3_key = wx_v3_key,
    });
    auto stripe = std::make_shared<billing::stripe_payment_rail>(billing::stripe_rail_config{
        .webhook_secret = stripe_secret,
    });
    auto poll_rail = std::make_shared<pull_reconcile_rail>();
    rails->register_rail(alipay);
    rails->register_rail(wechat);
    rails->register_rail(stripe);
    rails->register_rail(poll_rail);

    auto capsules = std::make_shared<saas::tenant_capsule_store>();
    capsules->put({.tenant_id = "acme", .plan = "free", .allow_fast_mode = false});
    capsules->put({.tenant_id = "globex", .plan = "free", .allow_fast_mode = false});
    capsules->put({.tenant_id = "overseas", .plan = "free", .allow_fast_mode = false});

    saas::in_memory_gas_bank gas_bank;
    std::vector<std::string> published_events;
    saas::event_spine spine;
    spine.add_reactor({
        .name = "billing_audit",
        .topic_pattern = "billing.*",
        .handler = [&published_events](const saas::tenant_event& ev) -> cnetmod::task<bool>
        {
            published_events.push_back(ev.event_type);
            co_return true;
        },
    });

    auto engine = std::make_shared<billing::billing_engine>(
        *rails, capsules.get(),
        [&gas_bank](std::string_view tenant, std::int64_t amount)
        {
            gas_bank.credit(tenant, amount);
        },
        &spine);

    engine->register_plan({
        .plan_id = "pro_cny",
        .name = "Pro Monthly (CNY)",
        .interval_days = 30,
        .price = {.minor = 9900, .currency = "CNY"},
        .included_gas = 10'000,
        .capsule_template = {.plan = "pro_cny", .allow_thinking = true, .allow_fast_mode = true, .max_concurrent_streams = 8},
    });
    engine->register_plan({
        .plan_id = "pro_usd",
        .name = "Pro Monthly (USD)",
        .interval_days = 30,
        .price = {.minor = 1900, .currency = "USD"},
        .included_gas = 10'000,
        .capsule_template = {.plan = "pro_usd", .allow_thinking = true, .allow_fast_mode = true, .max_concurrent_streams = 8},
    });

    // 1. Alipay RSA2 checkout -> webhook -> deduplication -> guarded partial & full refunds.
    const auto acme = *saas::tenant_scope_issuer::issue_from_store(*capsules, "acme");
    const auto ali_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme, "pro_cny", "alipay", "idem-ali-1", "https://app.test/return"));
    const auto ali_co_dup = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme, "pro_cny", "alipay", "idem-ali-1", "https://app.test/return"));
    expect.check(ali_co.has_value() && ali_co_dup.has_value() &&
            ali_co->invoice.invoice_id == ali_co_dup->invoice.invoice_id,
        "idempotent checkout returns the same invoice on retry");

    const auto ali_body = std::format(
        R"({{"notify_id":"ali_evt_1","trade_status":"TRADE_SUCCESS","out_trade_no":"{}","trade_no":"20260001","total_amount_fen":9900}})",
        ali_co->invoice.invoice_id);
    const auto ali_sig = billing::sign_alipay_rsa2(rsa.private_pem, ali_body);
    expect.check(ali_sig.has_value(), "Alipay RSA2 signing succeeds");

    const auto ali_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *ali_sig}}, ali_body, 1'700'000'000);
    expect.check(ali_fact.has_value() && ali_fact->kind == billing::payment_fact_kind::payment_succeeded,
        "Alipay RSA2 webhook verifies real signature and parses payment_fact");
    expect.check(!alipay->verify_and_parse_webhook(
            {{"X-Alipay-Signature", "invalid_base64=="}}, ali_body, 1'700'000'000).has_value(),
        "Alipay rejects tampered RSA2 signature");

    const auto settled1 = cnetmod::sync_wait(engine->ingest_fact(*ali_fact));
    const auto settled_dup = cnetmod::sync_wait(engine->ingest_fact(*ali_fact));
    expect.check(settled1.has_value() && settled1->applied &&
            settled_dup.has_value() && settled_dup->deduplicated && !settled_dup->applied,
        "settlement engine applies once and deduplicates replayed Alipay webhook");
    expect.check(capsules->find("acme")->plan == "pro_cny" &&
            capsules->find("acme")->allow_fast_mode &&
            gas_bank.balance("acme") == 10'000,
        "paid invoice upgrades tenant_capsule and credits gas_bank");

    // Partial refund 6000 fen + attempted concurrent 5000 fen (must be rejected: 6000+5000 > 9900!).
    const auto ref1 = cnetmod::sync_wait(engine->request_refund(
        acme, ali_co->invoice.invoice_id, 6000, "partial",
        billing::clawback_policy::immediate_downgrade, "ref-idem-1"));
    const auto ref_over = cnetmod::sync_wait(engine->request_refund(
        acme, ali_co->invoice.invoice_id, 5000, "over_refund",
        billing::clawback_policy::immediate_downgrade, "ref-idem-over"));
    expect.check(ref1.has_value() && !ref_over &&
            ref_over.error() == error_code::request_idempotency_conflict,
        "refund guard mathematically blocks concurrent over-refund");

    // Settle ref1 (6000) and then request+settle remaining 3900 -> full refund downgrades capsule!
    const auto ref1_body = std::format(
        R"({{"notify_id":"ali_ref_evt_1","trade_status":"REFUND_SUCCESS","out_trade_no":"{}","out_request_no":"{}","total_amount_fen":6000}})",
        ali_co->invoice.invoice_id, ref1->refund_id);
    const auto ref1_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *billing::sign_alipay_rsa2(rsa.private_pem, ref1_body)}},
        ref1_body, 1'700'000'100);
    expect.check(ref1_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*ref1_fact))->applied,
        "partial refund settles cleanly");
    expect.check(engine->find_invoice(acme, ali_co->invoice.invoice_id)->status ==
            billing::invoice_status::partially_refunded &&
            capsules->find("acme")->plan == "pro_cny",
        "partial refund keeps subscription active while marking invoice partially_refunded");

    const auto ref2 = cnetmod::sync_wait(engine->request_refund(
        acme, ali_co->invoice.invoice_id, 3900, "remainder",
        billing::clawback_policy::immediate_downgrade, "ref-idem-2"));
    const auto ref2_body = std::format(
        R"({{"notify_id":"ali_ref_evt_2","trade_status":"REFUND_SUCCESS","out_trade_no":"{}","out_request_no":"{}","total_amount_fen":3900}})",
        ali_co->invoice.invoice_id, ref2->refund_id);
    const auto ref2_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *billing::sign_alipay_rsa2(rsa.private_pem, ref2_body)}},
        ref2_body, 1'700'000'200);
    expect.check(ref2.has_value() && ref2_fact.has_value() &&
            cnetmod::sync_wait(engine->ingest_fact(*ref2_fact))->applied,
        "final refund settles cleanly");
    expect.check(engine->find_invoice(acme, ali_co->invoice.invoice_id)->status ==
            billing::invoice_status::refunded &&
            capsules->find("acme")->plan == "free" &&
            !capsules->find("acme")->allow_fast_mode,
        "full refund downgrades tenant_capsule back to free");

    // 2. WeChat Pay v3 AEAD_AES_256_GCM real decryption & settlement.
    const auto globex = *saas::tenant_scope_issuer::issue_from_store(*capsules, "globex");
    const auto wx_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        globex, "pro_cny", "wechat_pay", "idem-wx-1", ""));
    const auto wx_plain = std::format(
        R"({{"out_trade_no":"{}","transaction_id":"4200001","total_fen":9900}})",
        wx_co->invoice.invoice_id);
    const auto wx_ct = billing::encrypt_wechat_v3_resource(
        wx_v3_key, "123456789012", "transaction", wx_plain);
    const auto wx_body = std::format(
        R"({{"id":"wx_evt_1","event_type":"TRANSACTION.SUCCESS","resource":{{"nonce":"123456789012","associated_data":"transaction","ciphertext":"{}"}}}})",
        *wx_ct);
    const auto wx_fact = wechat->verify_and_parse_webhook({}, wx_body, 1'700'000'300);
    expect.check(wx_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*wx_fact))->applied &&
            capsules->find("globex")->plan == "pro_cny",
        "WeChat Pay v3 AEAD_AES_256_GCM decrypts and upgrades tenant");

    // 3. Stripe HMAC-SHA256 webhook + replay window protection.
    const auto overseas = *saas::tenant_scope_issuer::issue_from_store(*capsules, "overseas");
    const auto st_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        overseas, "pro_usd", "stripe", "idem-st-1", "https://app.test/ok"));
    const auto st_body = std::format(
        R"({{"id":"evt_stripe_1","type":"checkout.session.completed","invoice_id":"{}","payment_intent":"pi_1","amount_minor":1900,"currency":"USD"}})",
        st_co->invoice.invoice_id);
    const auto st_sig = billing::sign_stripe_webhook(stripe_secret, 1'700'000'400, st_body);
    expect.check(!stripe->verify_and_parse_webhook(
            {{"Stripe-Signature", st_sig}}, st_body, 1'700'001'000).has_value(),
        "Stripe rejects stale webhook outside replay tolerance window");
    const auto st_fact = stripe->verify_and_parse_webhook(
        {{"Stripe-Signature", st_sig}}, st_body, 1'700'000'410);
    expect.check(st_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*st_fact))->applied &&
            capsules->find("overseas")->plan == "pro_usd",
        "Stripe HMAC-SHA256 webhook settles USD invoice and upgrades tenant");

    // 4. Active Pull Reconciler recovers a dropped webhook.
    const auto poll_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme, "pro_cny", "poll_mock", "idem-poll-1", ""));
    poll_rail->next_poll = billing::payment_fact{
        .rail_name = "poll_mock",
        .provider_event_id = "poll_evt_1",
        .kind = billing::payment_fact_kind::payment_succeeded,
        .invoice_id = poll_co->invoice.invoice_id,
        .amount = {.minor = 9900, .currency = "CNY"},
    };
    expect.check(cnetmod::sync_wait(engine->reconcile_open_invoices()) == 1 &&
            capsules->find("acme")->plan == "pro_cny",
        "active pull reconciler settles dropped-webhook invoice automatically");

    // 5. Global double-entry ledger conservation across CNY & USD.
    expect.check(engine->ledger().is_balanced("CNY") && engine->ledger().is_balanced("USD") &&
            published_events.size() >= 5,
        "double-entry ledger is strictly balanced across currencies and publishes events");

    // 6. Billing HTTP routes & OpenAPI 3.1 registration.
    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    web::declare_billing_routes(router, {
        .capsules = capsules,
        .rails = rails,
        .engine = engine,
        .openapi = openapi,
    });
    const auto spec_json =
        cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(spec_json.contains("\"/api/v1/billing/checkout\"") &&
            spec_json.contains("\"/api/v1/billing/refunds\"") &&
            spec_json.contains("\"/api/v1/billing/webhooks/{rail}\""),
        "billing REST and webhook routes register cleanly in OpenAPI 3.1");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_all_three_rails_and_settlement(expect);
    return expect.report();
}
