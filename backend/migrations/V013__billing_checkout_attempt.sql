-- Claim the business key before contacting the payment provider.
-- A row without a committed invoice must be reconciled before another attempt.
CREATE TABLE IF NOT EXISTS billing_checkout_attempt (
    tenant_id VARCHAR(64) NOT NULL,
    idempotency_key VARCHAR(128) NOT NULL,
    invoice_id VARCHAR(96) NOT NULL,
    return_url TEXT NOT NULL,
    checkout_url TEXT NULL,
    qr_code_url TEXT NULL,
    created_at_ms BIGINT NOT NULL,
    PRIMARY KEY (tenant_id, idempotency_key),
    UNIQUE KEY uq_checkout_attempt_invoice (invoice_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
