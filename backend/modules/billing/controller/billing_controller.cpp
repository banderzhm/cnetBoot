module;

#include <cnetmod/json_codec.hpp>

module cnetboot.billing.controller.billing_controller;

import std;
import cnetboot.billing.service.payment_rails;
import cnetboot.framework.web.openapi;
import cnetmod.coro.task;
import cnetmod.json;
import cnetmod.protocol.http;
import cnetboot.billing.controller.checkout_controller;
import cnetboot.billing.controller.refund_controller;
import cnetboot.billing.controller.invoice_controller;
import cnetboot.billing.dto.settlement_dto;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.billing_service;
import cnetboot.framework.error;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.error_response;
import cnetboot.framework.web.response;

namespace cnetboot::billing {
namespace {

namespace web = cnetboot::framework::web;

} // namespace

void bind_billing(web::service_api<billing_service> billing)
{
    auto& api = billing.router();
    bind_checkout(billing);
    bind_refund(billing);
    bind_invoice(billing);
    api.raw_post<void, dto::webhook_ack_response>(
        {
            .path = "/api/v1/billing/webhooks/:rail",
            .summary = "Receive signed provider webhook (alipay, wechat_pay, stripe)",
            .operation_id = "ingestPaymentWebhook",
            .tag = "billing",
            .is_anonymous = true,
            .external_callback = true,
        },
        [service = billing.instance()](cnetmod::http::request_context& req) -> cnetmod::task<void> {
            header_table headers;
            for (const auto key : webhook_headers::accepted)
            {
                if (const auto val = req.get_header(key); !val.empty())
                    headers.emplace(key, std::string{val});
            }

            const auto body = co_await req.read_full_body();
            const auto settled = co_await service->webhook(
                web::route_parameter(req, "rail"),
                headers,
                body);
            if (!settled)
            {
                web::respond_error(req, settled.error());
                co_return;
            }

            web::respond_json(req, *settled);
        });
}

} // namespace cnetboot::billing
