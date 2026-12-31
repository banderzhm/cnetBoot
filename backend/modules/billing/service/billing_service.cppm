export module cnetboot.billing.service.billing_service;

import std;
import cnetmod.coro.task;
import cnetboot.framework.error;
import cnetboot.framework.saas.tenant_capsule;
import cnetboot.billing.service.payment_rail;
import cnetboot.billing.service.settlement_engine;
import cnetboot.billing.dto.checkout_dto;
import cnetboot.billing.dto.invoice_dto;
import cnetboot.billing.dto.refund_dto;
import cnetboot.billing.dto.settlement_dto;

export namespace cnetboot::billing {

class billing_service
{
    using error = framework::error::error_code;
    template <class T>
    using result = cnetmod::task<std::expected<T, error>>;
    std::shared_ptr<billing_engine> engine_;

public:
    explicit billing_service(std::shared_ptr<billing_engine> engine);

    [[nodiscard]] auto checkout(
        const framework::saas::tenant_scope& scope,
        const dto::checkout_request& body) -> result<dto::checkout_response>;

    [[nodiscard]] auto refund(const framework::saas::tenant_scope& scope, const dto::refund_request& body)
        -> result<dto::refund_response>;

    [[nodiscard]] auto read_invoice(const framework::saas::tenant_scope& scope, std::string_view id)
        -> result<dto::invoice_response>;

    [[nodiscard]] auto webhook(std::string_view rail, const header_table& headers, std::string_view body)
        -> result<dto::webhook_ack_response>;
};

} // namespace cnetboot::billing
