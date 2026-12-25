-- V009__billing_and_payments.sql
-- Multi-channel payment clearinghouse tables: plans, subscriptions, invoices,
-- guarded refunds, webhook/reconciler fact deduplication, and double-entry ledger.

CREATE TABLE IF NOT EXISTS billing_plan (
    plan_id               VARCHAR(64)  NOT NULL PRIMARY KEY,
    name                  VARCHAR(128) NOT NULL,
    billing_interval_days INT          NOT NULL DEFAULT 30,
    amount_minor          BIGINT       NOT NULL,
    currency              CHAR(3)      NOT NULL DEFAULT 'CNY',
    included_gas          BIGINT       NOT NULL DEFAULT 0,
    capsule_template_json JSON         NULL,
    active                TINYINT(1)   NOT NULL DEFAULT 1,
    created_at_ms         BIGINT       NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS billing_subscription (
    subscription_id          VARCHAR(96) NOT NULL PRIMARY KEY,
    tenant_id                VARCHAR(64) NOT NULL,
    plan_id                  VARCHAR(64) NOT NULL,
    status                   VARCHAR(24) NOT NULL DEFAULT 'trialing',
    rail_name                VARCHAR(32) NOT NULL DEFAULT '',
    external_subscription_id VARCHAR(128) NOT NULL DEFAULT '',
    current_period_start_ms  BIGINT      NOT NULL DEFAULT 0,
    current_period_end_ms    BIGINT      NOT NULL DEFAULT 0,
    cancel_at_period_end     TINYINT(1)  NOT NULL DEFAULT 0,
    updated_at_ms            BIGINT      NOT NULL,
    INDEX idx_billing_sub_tenant (tenant_id),
    INDEX idx_billing_sub_external (rail_name, external_subscription_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS billing_invoice (
    invoice_id          VARCHAR(96)  NOT NULL PRIMARY KEY,
    tenant_id           VARCHAR(64)  NOT NULL,
    subscription_id     VARCHAR(96)  NOT NULL DEFAULT '',
    plan_id             VARCHAR(64)  NOT NULL DEFAULT '',
    status              VARCHAR(24)  NOT NULL DEFAULT 'open',
    amount_minor        BIGINT       NOT NULL,
    captured_minor      BIGINT       NOT NULL DEFAULT 0,
    refunded_minor      BIGINT       NOT NULL DEFAULT 0,
    pending_refund_minor BIGINT      NOT NULL DEFAULT 0,
    currency            CHAR(3)      NOT NULL DEFAULT 'CNY',
    rail_name           VARCHAR(32)  NOT NULL,
    external_payment_id VARCHAR(128) NOT NULL DEFAULT '',
    idempotency_key     VARCHAR(128) NOT NULL,
    created_at_ms       BIGINT       NOT NULL,
    paid_at_ms          BIGINT       NOT NULL DEFAULT 0,
    UNIQUE KEY uq_billing_invoice_idem (tenant_id, idempotency_key),
    INDEX idx_billing_invoice_tenant_status (tenant_id, status),
    INDEX idx_billing_invoice_external (rail_name, external_payment_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS billing_refund (
    refund_id          VARCHAR(96)  NOT NULL PRIMARY KEY,
    invoice_id         VARCHAR(96)  NOT NULL,
    tenant_id          VARCHAR(64)  NOT NULL,
    status             VARCHAR(24)  NOT NULL DEFAULT 'pending',
    amount_minor       BIGINT       NOT NULL,
    currency           CHAR(3)      NOT NULL DEFAULT 'CNY',
    rail_name          VARCHAR(32)  NOT NULL,
    external_refund_id VARCHAR(128) NOT NULL DEFAULT '',
    reason             VARCHAR(255) NOT NULL DEFAULT '',
    clawback_policy    VARCHAR(32)  NOT NULL DEFAULT 'immediate_downgrade',
    idempotency_key    VARCHAR(128) NOT NULL,
    created_at_ms      BIGINT       NOT NULL,
    settled_at_ms      BIGINT       NOT NULL DEFAULT 0,
    UNIQUE KEY uq_billing_refund_idem (tenant_id, idempotency_key),
    INDEX idx_billing_refund_invoice (invoice_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS billing_payment_fact_dedup (
    rail_name         VARCHAR(32)  NOT NULL,
    provider_event_id VARCHAR(160) NOT NULL,
    fact_kind         VARCHAR(32)  NOT NULL,
    invoice_id        VARCHAR(96)  NOT NULL DEFAULT '',
    processed_at_ms   BIGINT       NOT NULL,
    PRIMARY KEY (rail_name, provider_event_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS billing_ledger_journal (
    id             BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
    journal_id     VARCHAR(96)     NOT NULL,
    tenant_id      VARCHAR(64)     NOT NULL,
    debit_account  VARCHAR(128)    NOT NULL,
    credit_account VARCHAR(128)    NOT NULL,
    amount_minor   BIGINT          NOT NULL,
    currency       CHAR(3)         NOT NULL,
    reference      VARCHAR(160)    NOT NULL DEFAULT '',
    created_at_ms  BIGINT          NOT NULL,
    INDEX idx_billing_journal_tenant (tenant_id, created_at_ms)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
