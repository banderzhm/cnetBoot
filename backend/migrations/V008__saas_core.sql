-- V008__saas_core.sql
-- Multi-tenant SaaS core tables: tenant capsules, workspaces, OIDC/SSO links,
-- workspace invites, API keys, signed webhooks, double-entry gas ledger, and async jobs.

CREATE TABLE IF NOT EXISTS saas_tenant_capsule (
    tenant_id              VARCHAR(64)  NOT NULL PRIMARY KEY,
    plan                   VARCHAR(32)  NOT NULL DEFAULT 'free',
    version                BIGINT       NOT NULL DEFAULT 1,
    allowed_models_json    JSON         NULL,
    allow_thinking         TINYINT(1)   NOT NULL DEFAULT 1,
    allow_fast_mode        TINYINT(1)   NOT NULL DEFAULT 0,
    max_thinking_budget    INT          NOT NULL DEFAULT 0,
    max_concurrent_streams INT UNSIGNED NOT NULL DEFAULT 4,
    gas_exempt             TINYINT(1)   NOT NULL DEFAULT 0,
    byok_provider          VARCHAR(64)  NOT NULL DEFAULT '',
    features_json          JSON         NULL,
    status                 VARCHAR(16)  NOT NULL DEFAULT 'active',
    created_at             BIGINT       NOT NULL,
    updated_at             BIGINT       NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_workspace_membership (
    user_id                BIGINT UNSIGNED NOT NULL,
    tenant_id              VARCHAR(64)     NOT NULL,
    role                   VARCHAR(32)     NOT NULL DEFAULT 'member',
    dept_id                BIGINT UNSIGNED NOT NULL DEFAULT 0,
    data_scope             VARCHAR(16)     NOT NULL DEFAULT 'self_only',
    created_at             BIGINT          NOT NULL,
    PRIMARY KEY (user_id, tenant_id),
    INDEX idx_saas_membership_tenant (tenant_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_oidc_identity (
    provider               VARCHAR(32)     NOT NULL,
    subject                VARCHAR(128)    NOT NULL,
    user_id                BIGINT UNSIGNED NOT NULL,
    email                  VARCHAR(255)    NOT NULL DEFAULT '',
    email_verified         TINYINT(1)      NOT NULL DEFAULT 0,
    created_at             BIGINT          NOT NULL,
    PRIMARY KEY (provider, subject),
    INDEX idx_saas_oidc_user (user_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_workspace_invite (
    token                  VARCHAR(128)    NOT NULL PRIMARY KEY,
    tenant_id              VARCHAR(64)     NOT NULL,
    email                  VARCHAR(255)    NOT NULL,
    role                   VARCHAR(32)     NOT NULL DEFAULT 'member',
    dept_id                BIGINT UNSIGNED NOT NULL DEFAULT 0,
    expires_at_ms          BIGINT          NOT NULL DEFAULT 0,
    accepted               TINYINT(1)      NOT NULL DEFAULT 0,
    created_at             BIGINT          NOT NULL,
    INDEX idx_saas_invite_tenant (tenant_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_api_key (
    key_id                 VARCHAR(96)  NOT NULL PRIMARY KEY,
    tenant_id              VARCHAR(64)  NOT NULL,
    name                   VARCHAR(128) NOT NULL,
    prefix                 VARCHAR(32)  NOT NULL,
    key_hash               CHAR(64)     NOT NULL UNIQUE,
    scopes_json            JSON         NOT NULL,
    expires_at_ms          BIGINT       NOT NULL DEFAULT 0,
    revoked                TINYINT(1)   NOT NULL DEFAULT 0,
    created_at_ms          BIGINT       NOT NULL,
    INDEX idx_saas_apikey_tenant (tenant_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_webhook_subscription (
    subscription_id        VARCHAR(96)  NOT NULL PRIMARY KEY,
    tenant_id              VARCHAR(64)  NOT NULL,
    endpoint_url           VARCHAR(512) NOT NULL,
    encrypted_secret       TEXT         NOT NULL,
    events_json            JSON         NOT NULL,
    enabled                TINYINT(1)   NOT NULL DEFAULT 1,
    created_at             BIGINT       NOT NULL,
    INDEX idx_saas_webhook_tenant (tenant_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_gas_ledger (
    id                     BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,
    reservation_id         VARCHAR(96)     NOT NULL,
    tenant_id              VARCHAR(64)     NOT NULL,
    debit_account          VARCHAR(128)    NOT NULL,
    credit_account         VARCHAR(128)    NOT NULL,
    amount                 BIGINT          NOT NULL,
    reference              VARCHAR(128)    NOT NULL DEFAULT '',
    settled_at_ms          BIGINT          NOT NULL,
    INDEX idx_saas_ledger_tenant_time (tenant_id, settled_at_ms)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS saas_async_job (
    job_id                 VARCHAR(96)  NOT NULL PRIMARY KEY,
    tenant_id              VARCHAR(64)  NOT NULL,
    kind                   VARCHAR(64)  NOT NULL,
    status                 VARCHAR(16)  NOT NULL DEFAULT 'pending',
    progress_percent       INT          NOT NULL DEFAULT 0,
    result_object_key      VARCHAR(512) NOT NULL DEFAULT '',
    error_message          TEXT         NULL,
    created_at_ms          BIGINT       NOT NULL,
    updated_at_ms          BIGINT       NOT NULL,
    INDEX idx_saas_job_tenant_status (tenant_id, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
