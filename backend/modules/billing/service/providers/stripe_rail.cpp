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
    {"checkout.session.completed", payment_fact_kind::payment_succeeded},
    {"payment_intent.succeeded", payment_fact_kind::payment_succeeded},
    {"invoice.paid", payment_fact_kind::subscription_renewed},
    {"charge.refunded", payment_fact_kind::refund_succeeded},
    {"customer.subscription.deleted", payment_fact_kind::subscription_canceled},
});

using error_code = cnetboot::framework::error::error_code;
using cnetboot::framework::constant_time_equal;
using cnetboot::framework::crypto::hmac_sha256_hex;

} // namespace

auto sign_stripe_webhook(
    std::string_view webhook_secret,
    std::int64_t timestamp_sec,
    std::string_view payload) -> std::string
{
    const auto signed_payload = std::format("{}.{}", timestamp_sec, payload);
    return std::format("t={},v1={}", timestamp_sec, hmac_sha256_hex(webhook_secret, signed_payload));
}

stripe_payment_rail::stripe_payment_rail(stripe_rail_config config) noexcept
    : config_{std::move(config)}
{}

auto stripe_payment_rail::create_checkout(const checkout_request& req)
    -> cnetmod::task<std::expected<checkout_session, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(
            cnetmod::json::object({
                {"invoice_id", req.invoice_id},
                {"tenant_id", req.tenant_id},
                {"amount_minor", req.amount.minor},
                {"currency", req.amount.currency},
                {"success_url", req.return_url},
            }))
                              .value_or("{}");
        const auto resp = co_await config_.transport(
            gateway_http_request{
                .method = "POST",
                .url = std::format("{}/checkout/sessions", config_.api_base_url),
                .headers =
                    {
                        {"Authorization", std::format("Bearer {}", config_.api_key)},
                        {"Idempotency-Key", req.idempotency_key},
                        {"Content-Type", "application/json"},
                    },
                .body = body,
            });
        if (!resp || !resp->successful())
            co_return std::unexpected{resp ? resp->body : resp.error()};
        const auto doc = cnetmod::json::parse_document(resp->body);
        if (!doc || !doc->is_object())
            co_return std::unexpected{"invalid stripe checkout response"};
        co_return checkout_session{
            .rail_name = std::string{name()},
            .external_payment_id = cnetmod::json::value_or(*doc, "id", std::string{}),
            .checkout_url = cnetmod::json::value_or(*doc, "url", std::string{}),
        };
    }

    const auto id = std::format(
        "cs_live_{}_{}",
        req.invoice_id,
        sequence_.fetch_add(1, std::memory_order_relaxed) + 1);
    co_return checkout_session{
        .rail_name = std::string{name()},
        .external_payment_id = id,
        .checkout_url = std::format("{}/{}", config_.checkout_base_url, id),
    };
}

auto stripe_payment_rail::create_refund(const refund_command& cmd)
    -> cnetmod::task<std::expected<refund_receipt, std::string>>
{
    if (config_.transport)
    {
        const auto body = cnetmod::json::write_document(
            cnetmod::json::object({
                {"payment_intent", cmd.external_payment_id},
                {"amount", cmd.amount.minor},
                {"reason", cmd.reason},
            }))
                              .value_or("{}");
        const auto resp = co_await config_.transport(
            gateway_http_request{
                .method = "POST",
                .url = std::format("{}/refunds", config_.api_base_url),
                .headers =
                    {
                        {"Authorization", std::format("Bearer {}", config_.api_key)},
                        {"Idempotency-Key", cmd.idempotency_key},
                        {"Content-Type", "application/json"},
                    },
                .body = body,
            });
        if (!resp || !resp->successful())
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
        .external_refund_id =
            std::format("re_{}_{}", cmd.refund_id, sequence_.fetch_add(1, std::memory_order_relaxed) + 1),
        .settled_immediately = false,
    };
}

auto stripe_payment_rail::verify_and_parse_webhook(
    const header_table& headers,
    std::string_view body,
    std::int64_t now_sec) const -> std::expected<payment_fact, error_code>
{
    const auto sig_header = find_header(headers, webhook_headers::stripe_signature);
    if (sig_header.empty() || config_.webhook_secret.empty())
        return std::unexpected{error_code::auth_token_invalid};

    std::int64_t ts = 0;
    std::string_view v1;
    std::size_t pos = 0;
    while (pos < sig_header.size())
    {
        const auto comma = sig_header.find(',', pos);
        const auto part = sig_header.substr(
            pos,
            comma == std::string_view::npos ? sig_header.size() - pos : comma - pos);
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

    const auto effective_now = now_sec > 0 ? now_sec : cnetboot::framework::now_sec();
    if (ts <= 0 || v1.empty() || std::abs(effective_now - ts) > config_.tolerance_seconds)
        return std::unexpected{error_code::auth_token_expired};

    const auto expected_hex = hmac_sha256_hex(config_.webhook_secret, std::format("{}.{}", ts, body));
    if (!constant_time_equal(expected_hex, v1))
        return std::unexpected{error_code::auth_token_invalid};

    const auto doc = cnetmod::json::parse_document(body);
    if (!doc || !doc->is_object())
        return std::unexpected{error_code::request_invalid_argument};

    const auto type = cnetmod::json::value_or(*doc, "type", std::string{});
    const auto kind = webhook_events.lookup(type);
    if (!kind)
        return std::unexpected{kind.error()};

    return payment_fact{
        .rail_name = std::string{name()},
        .provider_event_id = cnetmod::json::value_or(*doc, "id", std::string{}),
        .kind = *kind,
        .invoice_id = cnetmod::json::value_or(*doc, "invoice_id", std::string{}),
        .refund_id = cnetmod::json::value_or(*doc, "refund_id", std::string{}),
        .subscription_id = cnetmod::json::value_or(*doc, "subscription_id", std::string{}),
        .external_payment_id = cnetmod::json::value_or(*doc, "payment_intent", std::string{}),
        .external_refund_id = cnetmod::json::value_or(*doc, "external_refund_id", std::string{}),
        .amount =
            {
                .minor = cnetmod::json::value_or(*doc, "amount_minor", std::int64_t{0}),
                .currency = cnetmod::json::value_or(*doc, "currency", std::string{"USD"}),
            },
        .occurred_at_ms = ts * 1000,
    };
}

auto stripe_payment_rail::query_status(std::string_view, std::string_view)
    -> cnetmod::task<std::expected<std::optional<payment_fact>, std::string>>
{
    co_return std::optional<payment_fact>{};
}

} // namespace cnetboot::billing
