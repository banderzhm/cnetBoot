#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

import std;
import cnetboot.billing.dto.checkout_dto;
import cnetboot.billing.dto.invoice_dto;
import cnetboot.billing.dto.refund_dto;
import cnetboot.billing.service.billing_service;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.api_router;
import cnetboot.framework.concurrency.distributed_lock;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.framework.error;
import cnetboot.framework.outbox;
import cnetboot.framework.transaction.unit_of_work;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.framework.saas.gas_meter;
import cnetboot.framework.saas.event_spine;
import cnetboot.billing.domain.money_ledger;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.payment_rails;
import cnetboot.billing.service.settlement_engine;
import cnetboot.framework.web.openapi;
import cnetboot.billing.controller.billing_controller;

namespace {

using error_code = cnetboot::framework::error::error_code;
namespace saas = cnetboot::framework::saas;
namespace billing = cnetboot::billing;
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
        std::println("framework_billing_clearinghouse: {} checks, {} failures", total_, failures_.size());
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

    auto name() const noexcept -> std::string_view override
    {
        return "poll_mock";
    }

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

using event_kind = billing::payment_fact_kind;

struct event_case
{
    std::string_view code;
    std::optional<event_kind> kind;
};

template <class Parse>
void check_provider_events(
    checklist& expect,
    std::string_view provider,
    std::initializer_list<event_case> cases,
    Parse parse)
{
    for (const auto& [code, kind] : cases)
    {
        const auto fact = parse(code);
        const bool matches = kind ? fact && fact->rail_name == provider && fact->kind == *kind
                                  : !fact && fact.error() == error_code::request_invalid_argument;
        expect.check(matches, std::format("{} event mapping for '{}'", provider, code));
    }
}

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
    // Exercise the real parsers with independent wire values, without applying settlements.
    check_provider_events(
        expect,
        "alipay",
        {
            {"TRADE_SUCCESS", event_kind::payment_succeeded},
            {"TRADE_FINISHED", event_kind::payment_succeeded},
            {"TRADE_CLOSED", event_kind::payment_failed},
            {"REFUND_SUCCESS", event_kind::refund_succeeded},
            {"", std::nullopt},
            {"trade_success", std::nullopt},
            {"REFUND.SUCCESS", std::nullopt},
        },
        [&](std::string_view status) {
            const auto body = std::format(R"({{"notify_id":"test","trade_status":"{}"}})", status);
            const auto signature = billing::sign_alipay_rsa2(rsa.private_pem, body).value();
            return alipay->verify_and_parse_webhook({{"X-Alipay-Signature", signature}}, body);
        });
    check_provider_events(
        expect,
        "stripe",
        {
            {"checkout.session.completed", event_kind::payment_succeeded},
            {"payment_intent.succeeded", event_kind::payment_succeeded},
            {"invoice.paid", event_kind::subscription_renewed},
            {"charge.refunded", event_kind::refund_succeeded},
            {"customer.subscription.deleted", event_kind::subscription_canceled},
            {"", std::nullopt},
            {"invoice.paid.extra", std::nullopt},
            {"TRADE_SUCCESS", std::nullopt},
        },
        [&](std::string_view type) {
            constexpr auto timestamp = 1'700'000'400;
            const auto body = std::format(R"({{"id":"test","type":"{}"}})", type);
            const auto signature = billing::sign_stripe_webhook(stripe_secret, timestamp, body);
            return stripe->verify_and_parse_webhook({{"Stripe-Signature", signature}}, body, timestamp);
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
        .handler = [&published_events](const saas::tenant_event& ev) -> cnetmod::task<bool> {
            published_events.push_back(ev.event_type);
            co_return true;
        },
    });

    bool callback_read_cache = false;
    namespace locks = cnetboot::framework::concurrency;
    auto shared_store = std::make_shared<locks::in_memory_lock_store>();
    auto manager = std::make_shared<locks::distributed_lock_manager>(shared_store);
    locks::distributed_lock_manager peer{shared_store};
    std::shared_ptr<billing::billing_engine> engine;
    engine = std::make_shared<billing::billing_engine>(
        *rails,
        capsules.get(),
        [&gas_bank, &engine, &callback_read_cache](std::string_view tenant, std::int64_t amount) {
            callback_read_cache = !engine->cache_metrics().empty();
            gas_bank.credit(tenant, amount);
        },
        &spine,
        manager);

    engine->register_plan({
        .plan_id = "pro_cny",
        .name = "Pro Monthly (CNY)",
        .interval_days = 30,
        .price = {.minor = 9900, .currency = "CNY"},
        .included_gas = 10'000,
        .capsule_template = {
            .plan = "pro_cny",
            .allow_thinking = true,
            .allow_fast_mode = true,
            .max_concurrent_streams = 8
        },
    });
    engine->register_plan({
        .plan_id = "pro_usd",
        .name = "Pro Monthly (USD)",
        .interval_days = 30,
        .price = {.minor = 1900, .currency = "USD"},
        .included_gas = 10'000,
        .capsule_template = {
            .plan = "pro_usd",
            .allow_thinking = true,
            .allow_fast_mode = true,
            .max_concurrent_streams = 8
        },
    });

    // 1. Alipay RSA2 checkout -> webhook -> deduplication -> guarded partial & full refunds.
    const auto acme = *saas::tenant_scope_issuer::issue_from_store(*capsules, "acme");
    {
        billing::billing_engine concurrent{*rails};
        concurrent.register_plan({.plan_id = "test", .price = {.minor = 100, .currency = "CNY"}});
        std::atomic_int failures{};
        std::barrier start{4};
        {
            std::vector<std::jthread> workers;
            for (int i = 0; i < 4; ++i)
                workers.emplace_back([&, i] {
                    start.arrive_and_wait();
                    for (int j = 0; j < 64; ++j)
                    {
                        const auto key = std::format("worker-{}-{}", i, j);
                        auto created = cnetmod::sync_wait(
                            concurrent.create_subscription_checkout(acme, "test", "poll_mock", key, ""));
                        if (!created ||
                            !cnetmod::sync_wait(
                                concurrent.find_invoice(acme, created->invoice.invoice_id)) ||
                            !cnetmod::sync_wait(
                                concurrent.find_subscription(acme, created->invoice.subscription_id)))
                            ++failures;
                    }
                });
        }
        expect.check(
            failures == 0 && concurrent.cache_metrics().contains("cached_invoices 256\n"),
            "concurrent checkouts and cache reads survive reservation reclamation");

        billing::settlement_mapper probe;
        bool conflict = false;
        int calls = 0;
        probe.checkout_invoice_id =
            [&](std::string_view,
                std::string_view) -> cnetmod::task<std::expected<std::optional<std::string>, std::string>> {
            if (++calls == 1)
            {
                auto duplicate = co_await concurrent.create_subscription_checkout(
                    acme,
                    "test",
                    "poll_mock",
                    "nested",
                    "");
                conflict = !duplicate && duplicate.error() == error_code::request_idempotency_conflict;
                co_return std::unexpected{std::string{"temporary failure"}};
            }
            co_return std::optional<std::string>{};
        };
        concurrent.set_persistence_sink(std::move(probe));
        auto failed = cnetmod::sync_wait(
            concurrent.create_subscription_checkout(acme, "test", "poll_mock", "nested", ""));
        auto retried = cnetmod::sync_wait(
            concurrent.create_subscription_checkout(acme, "test", "poll_mock", "nested", ""));
        expect.check(
            conflict && !failed && retried && calls == 2,
            "checkout rejects reentry during I/O and releases its key after a failed lookup");
    }

    const auto ali_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme,
        "pro_cny",
        "alipay",
        "idem-ali-1",
        "https://app.test/return"));
    const auto ali_co_dup = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme,
        "pro_cny",
        "alipay",
        "idem-ali-1",
        "https://app.test/return"));
    expect.check(
        ali_co.has_value() && ali_co_dup.has_value() &&
            ali_co->invoice.invoice_id == ali_co_dup->invoice.invoice_id,
        "idempotent checkout returns the same invoice on retry");

    auto service = std::make_shared<billing::billing_service>(engine);
    const auto retry = cnetmod::sync_wait(service->checkout(
        acme,
        {.planId = "pro_cny",
            .rail = "alipay",
            .idempotencyKey = "idem-ali-1",
            .returnUrl = "https://app.test/return"}));
    expect.check(
        retry && ali_co && retry->invoiceId == ali_co->invoice.invoice_id &&
            retry->subscriptionId == ali_co->subscription.subscription_id,
        "checkout DTO preserves the operation identity on retries");
    const auto missing = cnetmod::sync_wait(service->refund(acme, {}));
    expect.check(
        !missing && missing.error() == error_code::request_invalid_argument,
        "direct refund calls reject missing input");
    const auto wrong_plan = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme,
        "pro_usd",
        "alipay",
        "idem-ali-1",
        "https://app.test/return"));
    const auto wrong_rail = cnetmod::sync_wait(engine->create_subscription_checkout(
        acme,
        "pro_cny",
        "poll_mock",
        "idem-ali-1",
        "https://app.test/return"));
    expect.check(
        !wrong_plan && !wrong_rail && wrong_plan.error() == error_code::request_idempotency_conflict &&
            wrong_rail.error() == error_code::request_idempotency_conflict,
        "a checkout key cannot change plan or rail");

    const auto ali_body = std::format(
        R"({{"notify_id":"ali_evt_1","trade_status":"TRADE_SUCCESS","out_trade_no":"{}","trade_no":"20260001","total_amount_fen":9900}})",
        ali_co->invoice.invoice_id);
    const auto ali_sig = billing::sign_alipay_rsa2(rsa.private_pem, ali_body);
    expect.check(ali_sig.has_value(), "Alipay RSA2 signing succeeds");

    const auto ali_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *ali_sig}},
        ali_body,
        1'700'000'000);
    expect.check(
        ali_fact.has_value() && ali_fact->kind == billing::payment_fact_kind::payment_succeeded,
        "Alipay RSA2 webhook verifies real signature and parses payment_fact");
    expect.check(
        !alipay
            ->verify_and_parse_webhook(
                {{"X-Alipay-Signature", "invalid_base64=="}},
                ali_body,
                1'700'000'000)
            .has_value(),
        "Alipay rejects tampered RSA2 signature");

    const auto forecast = billing::plan_settlement(*ali_fact, {.invoice = &ali_co->invoice}, 123);
    expect.check(
        forecast && forecast->applied && forecast->invoice && forecast->journal &&
            forecast->invoice->status == billing::invoice_status::paid &&
            forecast->journal->created_at_ms == 123 &&
            ali_co->invoice.status == billing::invoice_status::open,
        "settlement planning is deterministic and leaves the input invoice unchanged");
    const auto resource = "billing:invoice:" + ali_co->invoice.invoice_id;
    auto held = cnetmod::sync_wait(peer.try_lock(resource));
    const auto blocked_payment = cnetmod::sync_wait(engine->ingest_fact(*ali_fact));
    expect.check(
        held && *held && !blocked_payment &&
            blocked_payment.error() == error_code::request_idempotency_conflict &&
            cnetmod::sync_wait(engine->find_invoice(acme, ali_co->invoice.invoice_id))->status ==
                billing::invoice_status::open,
        "a competing instance blocks settlement before local changes");
    if (held && *held)
        (void)cnetmod::sync_wait((**held).release());
    const billing::header_table headers{{"X-Alipay-Signature", *ali_sig}};
    const auto unknown = cnetmod::sync_wait(engine->ingest_webhook("unknown", headers, ali_body));
    const auto invalid = cnetmod::sync_wait(engine->ingest_webhook(ali_fact->rail_name, {}, ali_body));
    expect.check(
        !unknown && unknown.error() == error_code::request_not_found && !invalid &&
            cnetmod::sync_wait(engine->find_invoice(acme, ali_co->invoice.invoice_id))->status ==
                billing::invoice_status::open,
        "unknown rails and unsigned callbacks cannot apply a settlement");
    const auto settled1 = cnetmod::sync_wait(
        engine->ingest_webhook(ali_fact->rail_name, headers, ali_body));
    const auto settled_dup = cnetmod::sync_wait(
        engine->ingest_webhook(ali_fact->rail_name, headers, ali_body));
    expect.check(
        settled1.has_value() && settled1->applied && settled_dup.has_value() && settled_dup->deduplicated &&
            !settled_dup->applied,
        "settlement engine applies once and deduplicates replayed Alipay webhook");
    expect.check(
        capsules->find("acme")->plan == "pro_cny" && capsules->find("acme")->allow_fast_mode &&
            callback_read_cache && gas_bank.balance("acme") == 10'000,
        "paid invoice upgrades tenant_capsule and credits gas_bank");

    // Partial refund 6000 fen + attempted concurrent 5000 fen (must be rejected: 6000+5000 > 9900!).
    auto reserved = cnetmod::sync_wait(peer.try_lock(resource));
    const auto blocked_refund = cnetmod::sync_wait(engine->request_refund(
        acme,
        ali_co->invoice.invoice_id,
        6000,
        "partial",
        billing::clawback_policy::immediate_downgrade,
        "ref-idem-1"));
    expect.check(
        reserved && *reserved && !blocked_refund &&
            blocked_refund.error() == error_code::request_idempotency_conflict &&
            cnetmod::sync_wait(engine->find_invoice(acme, ali_co->invoice.invoice_id))
                    ->pending_refund_minor == 0,
        "refunds share the webhook lease and contention leaves no reservation");
    if (reserved && *reserved)
        (void)cnetmod::sync_wait((**reserved).release());
    const auto ref1 = cnetmod::sync_wait(engine->request_refund(
        acme,
        ali_co->invoice.invoice_id,
        6000,
        "partial",
        billing::clawback_policy::immediate_downgrade,
        "ref-idem-1"));
    const auto invoice_view = cnetmod::sync_wait(service->read_invoice(acme, ali_co->invoice.invoice_id));
    expect.check(
        invoice_view && invoice_view->refundableMinor == 3900 && invoice_view->currency == "CNY",
        "invoice DTO reflects the pending refund reservation");
    const auto ref_over = cnetmod::sync_wait(engine->request_refund(
        acme,
        ali_co->invoice.invoice_id,
        5000,
        "over_refund",
        billing::clawback_policy::immediate_downgrade,
        "ref-idem-over"));
    expect.check(
        ref1.has_value() && !ref_over && ref_over.error() == error_code::request_idempotency_conflict,
        "refund guard mathematically blocks concurrent over-refund");

    // Settle ref1 (6000) and then request+settle remaining 3900 -> full refund downgrades capsule!
    const auto ref1_body = std::format(
        R"({{"notify_id":"ali_ref_evt_1","trade_status":"REFUND_SUCCESS","out_trade_no":"{}","out_request_no":"{}","total_amount_fen":6000}})",
        ali_co->invoice.invoice_id,
        ref1->refund_id);
    const auto ref1_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *billing::sign_alipay_rsa2(rsa.private_pem, ref1_body)}},
        ref1_body,
        1'700'000'100);
    expect.check(
        ref1_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*ref1_fact))->applied,
        "partial refund settles cleanly");
    expect.check(
        cnetmod::sync_wait(engine->find_invoice(acme, ali_co->invoice.invoice_id))->status ==
                billing::invoice_status::partially_refunded &&
            capsules->find("acme")->plan == "pro_cny",
        "partial refund keeps subscription active while marking invoice partially_refunded");

    const auto ref2 = cnetmod::sync_wait(engine->request_refund(
        acme,
        ali_co->invoice.invoice_id,
        3900,
        "remainder",
        billing::clawback_policy::immediate_downgrade,
        "ref-idem-2"));
    const auto ref2_body = std::format(
        R"({{"notify_id":"ali_ref_evt_2","trade_status":"REFUND_SUCCESS","out_trade_no":"{}","out_request_no":"{}","total_amount_fen":3900}})",
        ali_co->invoice.invoice_id,
        ref2->refund_id);
    const auto ref2_fact = alipay->verify_and_parse_webhook(
        {{"X-Alipay-Signature", *billing::sign_alipay_rsa2(rsa.private_pem, ref2_body)}},
        ref2_body,
        1'700'000'200);
    expect.check(
        ref2.has_value() && ref2_fact.has_value() &&
            cnetmod::sync_wait(engine->ingest_fact(*ref2_fact))->applied,
        "final refund settles cleanly");
    expect.check(
        cnetmod::sync_wait(engine->find_invoice(acme, ali_co->invoice.invoice_id))->status ==
                billing::invoice_status::refunded &&
            capsules->find("acme")->plan == "free" && !capsules->find("acme")->allow_fast_mode,
        "full refund downgrades tenant_capsule back to free");

    // 2. WeChat Pay v3 AEAD_AES_256_GCM real decryption & settlement.
    const auto globex = *saas::tenant_scope_issuer::issue_from_store(*capsules, "globex");
    const auto wx_co = cnetmod::sync_wait(
        engine->create_subscription_checkout(globex, "pro_cny", "wechat_pay", "idem-wx-1", ""));
    const auto wx_plain = std::format(
        R"({{"out_trade_no":"{}","transaction_id":"4200001","total_fen":9900}})",
        wx_co->invoice.invoice_id);
    const auto wx_ct =
        billing::encrypt_wechat_v3_resource(wx_v3_key, "123456789012", "transaction", wx_plain);
    check_provider_events(
        expect,
        "wechat_pay",
        {
            {"TRANSACTION.SUCCESS", event_kind::payment_succeeded},
            {"REFUND.SUCCESS", event_kind::refund_succeeded},
            {"REFUND.ABNORMAL", event_kind::refund_failed},
            {"REFUND.CLOSED", event_kind::refund_failed},
            {"", std::nullopt},
            {"REFUND", std::nullopt},
            {"REFUND_SUCCESS", std::nullopt},
        },
        [&](std::string_view type) {
            const auto body = std::format(
                R"({{"id":"test","event_type":"{}","resource":{{"nonce":"123456789012","associated_data":"transaction","ciphertext":"{}"}}}})",
                type,
                *wx_ct);
            return wechat->verify_and_parse_webhook({}, body);
        });
    const auto wx_body = std::format(
        R"({{"id":"wx_evt_1","event_type":"TRANSACTION.SUCCESS","resource":{{"nonce":"123456789012","associated_data":"transaction","ciphertext":"{}"}}}})",
        *wx_ct);
    const auto wx_fact = wechat->verify_and_parse_webhook({}, wx_body, 1'700'000'300);
    expect.check(
        wx_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*wx_fact))->applied &&
            capsules->find("globex")->plan == "pro_cny",
        "WeChat Pay v3 AEAD_AES_256_GCM decrypts and upgrades tenant");

    // 3. Stripe HMAC-SHA256 webhook + replay window protection.
    const auto overseas = *saas::tenant_scope_issuer::issue_from_store(*capsules, "overseas");
    const auto st_co = cnetmod::sync_wait(engine->create_subscription_checkout(
        overseas,
        "pro_usd",
        "stripe",
        "idem-st-1",
        "https://app.test/ok"));
    const auto st_body = std::format(
        R"({{"id":"evt_stripe_1","type":"checkout.session.completed","invoice_id":"{}","payment_intent":"pi_1","amount_minor":1900,"currency":"USD"}})",
        st_co->invoice.invoice_id);
    const auto st_sig = billing::sign_stripe_webhook(stripe_secret, 1'700'000'400, st_body);
    expect.check(
        !stripe->verify_and_parse_webhook({{"Stripe-Signature", st_sig}}, st_body, 1'700'001'000)
            .has_value(),
        "Stripe rejects stale webhook outside replay tolerance window");
    const auto st_fact = stripe->verify_and_parse_webhook(
        {{"Stripe-Signature", st_sig}},
        st_body,
        1'700'000'410);
    expect.check(
        st_fact.has_value() && cnetmod::sync_wait(engine->ingest_fact(*st_fact))->applied &&
            capsules->find("overseas")->plan == "pro_usd",
        "Stripe HMAC-SHA256 webhook settles USD invoice and upgrades tenant");

    // 4. Active Pull Reconciler recovers a dropped webhook.
    const auto poll_co = cnetmod::sync_wait(
        engine->create_subscription_checkout(acme, "pro_cny", "poll_mock", "idem-poll-1", ""));
    poll_rail->next_poll = billing::payment_fact{
        .rail_name = "poll_mock",
        .provider_event_id = "poll_evt_1",
        .kind = billing::payment_fact_kind::payment_succeeded,
        .invoice_id = poll_co->invoice.invoice_id,
        .amount = {.minor = 9900, .currency = "CNY"},
    };
    expect.check(
        cnetmod::sync_wait(engine->reconcile_open_invoices()) == 1 &&
            capsules->find("acme")->plan == "pro_cny",
        "active pull reconciler settles dropped-webhook invoice automatically");

    // 5. Global double-entry ledger conservation across CNY & USD.
    expect.check(
        cnetmod::sync_wait(engine->ledger_snapshot()).is_balanced("CNY") &&
            cnetmod::sync_wait(engine->ledger_snapshot()).is_balanced("USD") &&
            published_events.size() >= 5,
        "double-entry ledger is strictly balanced across currencies and publishes events");

    // 6. Billing HTTP routes & OpenAPI 3.1 registration.
    cnetmod::http::router router;
    auto openapi = std::make_shared<web::openapi_builder>();
    billing::bind_billing({{router, openapi, capsules}, service});
    const auto spec_json = cnetmod::json::write_document(openapi->build_document()).value_or("");
    expect.check(
        spec_json.contains("\"/api/v1/billing/checkout\"") &&
            spec_json.contains("\"/api/v1/billing/refunds\"") &&
            spec_json.contains("\"/api/v1/billing/webhooks/{rail}\""),
        "billing REST and webhook routes register cleanly in OpenAPI 3.1");

    // 7. Transactional rollback on DB sink failure preserves zero memory/DB drift.
    struct fake_tx_backend final : public cnetboot::framework::transaction::transaction_backend
    {
        bool lose_reply{};
        int begins{};
        int commits{};
        int rollbacks{};
        auto begin() -> cnetmod::task<std::expected<void, std::string>> override
        {
            ++begins;
            co_return {};
        }
        auto commit() -> cnetmod::task<std::expected<void, std::string>> override
        {
            if (lose_reply)
                throw std::runtime_error("commit response lost");
            ++commits;
            co_return {};
        }
        auto rollback() -> cnetmod::task<void> override
        {
            ++rollbacks;
            co_return;
        }
    };

    fake_tx_backend tx_backend;
    billing::billing_engine split{*rails, capsules.get(), nullptr, &spine};
    split.register_plan(
        billing::plan_definition{
            .plan_id = "pro_cny",
            .name = "Pro",
            .interval_days = 30,
            .price = {.minor = 9900, .currency = "CNY"}
        });
    int writes = 0;
    split.set_persistence_sink({
        .save_invoice =
            [&](const billing::invoice_record&) -> cnetmod::task<std::expected<void, std::string>> {
            ++writes;
            co_return std::unexpected{std::string{"invoice failed"}};
        },
        .save_subscription =
            [&](const billing::subscription_record&) -> cnetmod::task<std::expected<void, std::string>> {
            ++writes;
            co_return {};
        },
    });
    auto refused = cnetmod::sync_wait(
        split.create_subscription_checkout(acme, "pro_cny", "poll_mock", "split", ""));
    expect.check(
        !refused && refused.error() == error_code::upstream_unavailable && writes == 0,
        "split writers require a transaction before either write");
    auto outbox_store = std::make_shared<cnetboot::framework::outbox::in_memory_outbox_store>();
    auto tx_engine = std::make_shared<billing::billing_engine>(*rails, capsules.get(), nullptr, &spine);
    tx_engine->register_plan(
        billing::plan_definition{
            .plan_id = "pro_cny",
            .name = "Pro Monthly (CNY)",
            .interval_days = 30,
            .price = {.minor = 9900, .currency = "CNY"},
            .included_gas = 0,
            .capsule_template = {.plan = "pro_cny", .allow_fast_mode = true, .max_concurrent_streams = 4},
        });

    bool mixed_rejected = false;
    try
    {
        tx_engine->set_persistence_sink(
            {.transaction = &tx_backend,
                .commit_atomic = [](const billing::settlement_commit_bundle&)
                    -> cnetmod::task<std::expected<bool, std::string>> { co_return true; }});
    }
    catch (const std::invalid_argument&)
    {
        mixed_rejected = true;
    }
    expect.check(mixed_rejected, "atomic settlement rejects an outer transaction");

    bool fail_journal = true;
    std::set<std::pair<std::string, std::string>> db_facts;
    tx_engine->set_persistence_sink({
        .transaction = &tx_backend,
        .save_invoice = [](const billing::invoice_record&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .save_subscription = [](const billing::subscription_record&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .append_journal =
            [&](const billing::journal_entry&) -> cnetmod::task<std::expected<void, std::string>> {
            if (fail_journal)
                co_return std::unexpected{std::string{"simulated db write failure"}};
            co_return {};
        },
        .record_payment_fact =
            [&](const billing::payment_fact& f) -> cnetmod::task<std::expected<bool, std::string>> {
            if (fail_journal)
                co_return true;
            co_return db_facts.emplace(f.rail_name, f.provider_event_id).second;
        },
        .append_outbox =
            [outbox_store](cnetboot::framework::outbox::outbox_event ev) {
                return outbox_store->append(std::move(ev));
            },
    });

    const auto tx_co = cnetmod::sync_wait(
        tx_engine->create_subscription_checkout(acme, "pro_cny", "poll_mock", "idem-tx-1", ""));
    expect.check(tx_co.has_value(), "transactional checkout succeeds");

    const billing::payment_fact tx_fact{
        .rail_name = "poll_mock",
        .provider_event_id = "tx_evt_1",
        .kind = billing::payment_fact_kind::payment_succeeded,
        .invoice_id = tx_co->invoice.invoice_id,
        .amount = {.minor = 9900, .currency = "CNY"},
    };
    const auto failed_settle = cnetmod::sync_wait(tx_engine->ingest_fact(tx_fact));
    expect.check(
        !failed_settle && failed_settle.error() == error_code::upstream_unavailable &&
            tx_backend.rollbacks == 1 &&
            cnetmod::sync_wait(tx_engine->find_invoice(acme, tx_co->invoice.invoice_id))->status ==
                billing::invoice_status::open,
        "failed DB write rolls back unit_of_work and leaves in-memory invoice open");

    fail_journal = false;
    const auto retried_settle = cnetmod::sync_wait(tx_engine->ingest_fact(tx_fact));
    const auto outbox_pending = cnetmod::sync_wait(
        outbox_store->count_by_status(cnetboot::framework::outbox::outbox_status::pending));
    expect.check(
        retried_settle.has_value() && retried_settle->applied &&
            cnetmod::sync_wait(tx_engine->find_invoice(acme, tx_co->invoice.invoice_id))->status ==
                billing::invoice_status::paid &&
            outbox_pending.has_value() && *outbox_pending == 1,
        "retry after rollback commits cleanly and writes billing.invoice.paid to outbox");

    tx_backend.lose_reply = true;
    const auto uncertain = cnetmod::sync_wait(
        tx_engine->create_subscription_checkout(acme, "pro_cny", "poll_mock", "idem-unknown", ""));
    expect.check(
        !uncertain && uncertain.error() == error_code::system_commit_unknown &&
            !cnetboot::framework::error::find(error_code::system_commit_unknown)->retryable,
        "unknown commit outcome requires reconciliation before retry");

    tx_backend.lose_reply = false;
    const auto blocked = cnetmod::sync_wait(
        tx_engine->create_subscription_checkout(acme, "pro_cny", "poll_mock", "idem-unknown", ""));
    expect.check(
        !blocked && blocked.error() == error_code::system_commit_unknown,
        "an unresolved checkout cannot run again");

    // 8. Cold-start hydration + cross-instance DB deduplication + pull reconciliation.
    auto restarted_engine =
        std::make_shared<billing::billing_engine>(*rails, capsules.get(), nullptr, &spine);
    restarted_engine->register_plan(
        billing::plan_definition{
            .plan_id = "pro_cny",
            .name = "Pro Monthly (CNY)",
            .interval_days = 30,
            .price = {.minor = 9900, .currency = "CNY"},
            .capsule_template = {.plan = "pro_cny", .allow_fast_mode = true, .max_concurrent_streams = 4},
        });
    restarted_engine->set_persistence_sink({
        .record_payment_fact =
            [&](const billing::payment_fact& f) -> cnetmod::task<std::expected<bool, std::string>> {
            co_return db_facts.emplace(f.rail_name, f.provider_event_id).second;
        },
    });
    billing::billing_snapshot cold_snap;
    cold_snap.invoices.push_back(
        billing::invoice_record{
            .invoice_id = "inv-hydrated-1",
            .tenant_id = "acme",
            .subscription_id = "sub-hydrated-1",
            .plan_id = "pro_cny",
            .status = billing::invoice_status::open,
            .amount = {.minor = 9900, .currency = "CNY"},
            .rail_name = "poll_mock",
            .idempotency_key = "idem-hydrated-1",
        });
    cold_snap.subscriptions.push_back(
        billing::subscription_record{
            .subscription_id = "sub-hydrated-1",
            .tenant_id = "acme",
            .plan_id = "pro_cny",
            .status = billing::subscription_status::trialing,
            .rail_name = "poll_mock",
        });
    cnetmod::sync_wait(restarted_engine->hydrate(cold_snap));

    const auto cross_dup = cnetmod::sync_wait(restarted_engine->ingest_fact(tx_fact));
    expect.check(
        cross_dup.has_value() && cross_dup->deduplicated && !cross_dup->applied,
        "restarted instance deduplicates replayed webhook via durable DB fact table");

    poll_rail->next_poll = billing::payment_fact{
        .rail_name = "poll_mock",
        .provider_event_id = "poll_hydrated_evt_1",
        .kind = billing::payment_fact_kind::payment_succeeded,
        .invoice_id = "inv-hydrated-1",
        .amount = {.minor = 9900, .currency = "CNY"},
    };
    expect.check(
        cnetmod::sync_wait(restarted_engine->reconcile_open_invoices()) == 1 &&
            cnetmod::sync_wait(restarted_engine->find_invoice(acme, "inv-hydrated-1"))->status ==
                billing::invoice_status::paid,
        "hydrated engine reconciles pre-restart open invoice automatically");

    // 9. Cache-aside DB fallback: after cold restart, a historical paid invoice not present
    //    in the bounded startup snapshot can still be refunded seamlessly.
    auto cache_aside_engine =
        std::make_shared<billing::billing_engine>(*rails, capsules.get(), nullptr, &spine);
    billing::invoice_record historical_paid{
        .invoice_id = "inv-hist-paid-1",
        .tenant_id = "acme",
        .subscription_id = "sub-hist-1",
        .plan_id = "pro_cny",
        .status = billing::invoice_status::paid,
        .amount = {.minor = 9900, .currency = "CNY"},
        .captured_minor = 9900,
        .rail_name = "poll_mock",
        .external_payment_id = "ext-hist-1",
        .idempotency_key = "idem-hist-1",
    };
    billing::subscription_record historical_sub{
        .subscription_id = "sub-hist-1",
        .tenant_id = "acme",
        .plan_id = "pro_cny",
        .status = billing::subscription_status::active,
        .rail_name = "poll_mock",
    };
    int db_invoice_loads = 0;
    int db_sub_loads = 0;
    cache_aside_engine->set_persistence_sink({
        .save_invoice = [](const billing::invoice_record&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .save_subscription = [](const billing::subscription_record&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .save_refund = [](const billing::refund_record&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .append_journal = [](const billing::journal_entry&)
            -> cnetmod::task<std::expected<void, std::string>> { co_return {}; },
        .save_capsule = [](const saas::tenant_capsule&) -> cnetmod::task<std::expected<void, std::string>> {
            co_return {};
        },
        .load_invoice = [&](std::string_view id)
            -> cnetmod::task<std::expected<std::optional<billing::invoice_record>, std::string>> {
            ++db_invoice_loads;
            if (id == historical_paid.invoice_id)
                co_return std::optional{historical_paid};
            co_return std::optional<billing::invoice_record>{std::nullopt};
        },
        .load_subscription = [&](std::string_view id)
            -> cnetmod::task<std::expected<std::optional<billing::subscription_record>, std::string>> {
            ++db_sub_loads;
            if (id == historical_sub.subscription_id)
                co_return std::optional{historical_sub};
            co_return std::optional<billing::subscription_record>{std::nullopt};
        },
    });
    auto stale = historical_paid;
    stale.status = billing::invoice_status::open;
    billing::billing_engine remote{*rails, nullptr, {}, nullptr, manager};
    cnetmod::sync_wait(remote.hydrate({.invoices = {stale}}));
    remote.set_persistence_sink({
        .load_invoice = [&](std::string_view)
            -> cnetmod::task<std::expected<std::optional<billing::invoice_record>, std::string>> {
            co_return std::optional{historical_paid};
        },
    });
    auto delayed = *ali_fact;
    delayed.invoice_id = stale.invoice_id;
    delayed.provider_event_id = "delayed-after-other-instance";
    auto ignored = cnetmod::sync_wait(remote.ingest_fact(delayed));
    const auto refreshed = cnetmod::sync_wait(remote.find_invoice(acme, stale.invoice_id));
    expect.check(
        ignored && !ignored->applied && refreshed && refreshed->status == billing::invoice_status::paid,
        "a stale open invoice cannot be settled after another instance captured it");

    // Confirm the paid invoice is NOT in memory before request_refund.
    expect.check(
        !cnetmod::sync_wait(cache_aside_engine->find_invoice(acme, "inv-hist-paid-1")).has_value(),
        "historical paid invoice is absent from bounded in-memory snapshot after restart");
    const auto hist_ref = cnetmod::sync_wait(cache_aside_engine->request_refund(
        acme,
        "inv-hist-paid-1",
        9900,
        "post-restart refund",
        billing::clawback_policy::immediate_downgrade,
        "idem-hist-ref-1"));
    expect.check(
        hist_ref.has_value() && hist_ref->status == billing::refund_status::succeeded &&
            db_invoice_loads == 1 && db_sub_loads == 1 &&
            cnetmod::sync_wait(cache_aside_engine->find_invoice(acme, "inv-hist-paid-1"))->status ==
                billing::invoice_status::refunded,
        "cache-aside DB fallback loads historical paid invoice & subscription and settles refund cleanly");
}

} // namespace

auto main() -> int
{
    checklist expect;
    check_all_three_rails_and_settlement(expect);
    return expect.report();
}
