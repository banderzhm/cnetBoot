# cnetBoot

[![CI](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml/badge.svg)](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml)
[![C++23 Modules](https://img.shields.io/badge/C%2B%2B-23%20Modules-00599C.svg)](https://isocpp.org/)
[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](https://github.com/the-shop/mitnc/blob/main/LICENSE)

**A self-verifying, single-binary C++23 multi-tenant SaaS backend platform built on [`cnetmod`](https://github.com/banderzhm/cnetmod).**

cnetBoot pairs Spring-style modular layering with native C++23 coroutines, compile-time contract reflection, strict multi-tenant isolation, and a turnkey observability & chaos-verification pipeline — with zero industry-specific business coupling.

---

## Key Capabilities

| Pillar | What's Built In |
| :--- | :--- |
| **Compile-Time Contracts** | C++23 Modules with a mandatory build-time architecture gate (`cnetboot_architecture_gate`), zero-macro `api_router`, declarative `resource_builder`, automatic RFC 9457 DTO validation, and offline single-binary export of `openapi.json`, `client.ts`, and `rbac_seed.sql`. |
| **Multi-Tenant SaaS & RBAC** | Dual-axis pyramid data scopes (Tenant × Department), JWT + Redis sessions with idle renewal/revocation/login brute-force lockouts, tenant capsules, API keys, AES-256-GCM secret vault (tenant AAD), signed webhooks, OIDC/SSO, and GDPR tenant export/suspension. |
| **Streaming Files & Multipart** | Unified `object_storage` for local disk and S3/MinIO/R2, `path_guard` traversal/symlink confinement, `HEAD` + RFC 9110 `Range` (`206`/`416`) streaming downloads via 64 KiB back-pressured `response_body_source`, `multipart/form-data`, resumable 4-step multipart uploads, and scheduled `multipart-gc` orphan cleanup. |
| **Async Messaging & DB Resilience** | Pluggable `mq.backend`: `outbox`, `redis_stream`, `amqp` (0-9-1 w/ publisher confirms), `amqp10` (native AMQP 1.0), `kafka`, and `mqtt` — with exponential-backoff reconnect on broker jitter; MySQL/PostgreSQL transient error retry (`2006/2013/1213/1205`, `40001/40P01/57P01/08006`); distributed Redis locks & job scheduler. |
| **Commercial Billing & Metered AI** | Integer-only double-entry ledger, Stripe / Alipay / WeChat Pay v3 payment rails, explicitly opted-in multi-provider / multi-model / multi-key AI routing with transparent gas metering, and provider-neutral multi-turn SSE chat. |
| **Edge, Observability & Chaos** | Lock-free per-loop `thread_local` SSRF-guarded outbound HTTP client, W3C `traceparent` tracing, Prometheus `/metrics` (HTTP + process RSS / Open FDs / Threads / In-Flight), turnkey Prometheus + Grafana dashboard, `k6` stress/soak suite, and live Docker chaos verification. |

---

## Architecture

```text
                       cnetboot_server (Single Binary)
                                     │
                 ┌───────────────────┴───────────────────┐
                 │           backend/bootstrap           │
                 │  CLI (serve / doctor / export / ver)  │
                 │   Module Catalog & Composition Root   │
                 └───────────────────┬───────────────────┘
                                     │
        ┌────────────────────────────┼────────────────────────────┐
        ▼                            ▼                            ▼
  modules/system              modules/tenant               modules/billing
  modules/ai                  modules/chat                 (your modules...)
  [controller → dto → service → domain → mapper]
        │                            │                            │
        └────────────────────────────┼────────────────────────────┘
                                     ▼
  ┌──────────────────────────────────────────────────────────────────────┐
  │                         backend/framework                            │
  │  security (JWT/RBAC/Vault)  │  framework_web (api_router/OpenAPI/    │
  │                             │    rate_limit/idempotency/health)      │
  │  framework_infra (MySQL/    │  framework_core (errors/crypto/        │
  │    Redis/MQ/S3/Scheduler)   │    storage/path_guard/saas/retry)      │
  └──────────────────────────────────┬───────────────────────────────────┘
                                     ▼
                 3rdparty/cnetmod (C++23 Modules, io_uring/IOCP)
```

Business modules never depend on each other's internals and never leak vertical domain vocabulary into `framework/`. Every default build runs `cnetboot_architecture_gate` to enforce module boundaries, naming rules, and English-only source contracts.

---

## Quick Start

### 1. Clone with the pinned `cnetmod` submodule

```bash
git clone --recurse-submodules --shallow-submodules https://github.com/banderzhm/cnetBoot.git
cd cnetBoot

# For an existing checkout:
git submodule update --init --depth 1 -- 3rdparty/cnetmod
```

> cnetBoot never uses vcpkg and never reads a sibling `cnetmod` checkout. The prebuild scripts compile `cnetmod` and its required bundled dependencies into an isolated local package (`3rdparty/wsl-clang` or `3rdparty/windows`).

### 2. Build

#### Linux / WSL2 (Clang 23 + Ninja + mold)

```bash
# Prebuild isolated cnetmod (add CNETBOOT_ENABLE_MQ_PROTOCOLS=1 for AMQP/Kafka/MQTT)
./script/wsl_clang_3rdparty_build.sh

# Build cnetBoot + mandatory architecture gate + tests
CNETBOOT_BUILD_TESTING=ON ./script/wsl_clang_build.sh
ctest --test-dir backend/build-clang --output-on-failure -j4
```

#### Windows (MSVC x64 + Ninja)

```powershell
# Prebuild isolated cnetmod (add -EnableMqProtocols for AMQP/Kafka/MQTT)
.\script\windows_3rdparty_build.ps1

# Build cnetBoot + mandatory architecture gate + tests
.\script\windows_build.ps1 -BuildTests
ctest --test-dir backend/build-windows -C Release --output-on-failure
```

### 3. Single-Binary CLI

```bash
# Inspect exact build provenance (version, git SHA, build UTC, enabled MQ protocols)
cnetboot_server --version
cnetboot_server --version --json

# Run full YAML schema + security preflight diagnostics (fail-closed in prod_durable)
cnetboot_server doctor --config backend/config/application.yaml --profile prod_durable --json

# Export OpenAPI 3.1 spec, zero-dependency TypeScript SDK, and RBAC SQL seed offline
cnetboot_server export-artifacts --out ./dist-artifacts

# Start the HTTP server (runs schema migrations, RBAC sync, preflight BIT, graceful SIGTERM drain)
cnetboot_server serve --config backend/config/application.yaml
```

---

## Docker Stack, Observability & Stress Testing

### Core Stack (MySQL 8.4 + Redis 7 + cnetBoot)

```bash
docker compose up -d
# Optional S3-compatible storage (SeaweedFS):
docker compose --profile s3 up -d
```

### Live Monitoring (Prometheus + Provisioned Grafana Dashboard)

```bash
docker compose --profile monitoring up -d
```

- **Grafana**: [http://localhost:3000](http://localhost:3000) (anonymous admin enabled; opens directly to **cnetBoot Soak & Production Overview** with QPS, 2xx/4xx/5xx, p50/p95/p99 latency, active/in-flight requests, RSS memory leak watch, and open FD / thread watch).
- **Prometheus**: [http://localhost:9090](http://localhost:9090) (5s scrape interval + preloaded alert rules in `deploy/monitoring/alerts.yml`).

### Stress & Soak Testing (`k6`)

```bash
# Quick smoke check (30 VUs x 30s)
docker run --rm --network host -i grafana/k6 run - < script/soak_test.js

# Ramping stress test (10 -> 50 -> 150 -> 300 VUs)
docker run --rm --network host -e MODE=stress -i grafana/k6 run - < script/soak_test.js

# Long-running soak test (80 VUs x 30m) while watching Grafana RSS & FD curves
docker run --rm --network host -e MODE=soak -e VUS=80 -e DURATION=30m -i grafana/k6 run - < script/soak_test.js
```

*Baseline reference on WSL2 (30 VUs × 15s mixed load including live MySQL + Redis `/health/ready`, `/openapi/client.ts`, `/metrics`): ~3,950 req/s, 0.00% errors, p95 = 2.21 ms, p99 = 2.94 ms, ~29 MiB RSS.*

### Live Chaos Verification

```bash
# Verify MySQL 8.4 mid-flight restart auto-recovery + RabbitMQ 3/4 (AMQP 0-9-1 & 1.0)
# + Mosquitto 2 (MQTT) restart jitter + Apache Kafka 3.9 KRaft:
./script/chaos_verify.sh --all        # or --mysql / --mq

# Full container restart durability smoke test:
./script/prod_smoke_restart.sh
```

---

## Core API Surface

| Area | Representative Endpoints |
| :--- | :--- |
| **Health & Observability** | `GET /health/live`, `GET /health/ready`, `GET /metrics`, `GET /openapi.json`, `GET /openapi/client.ts`, `GET /docs` |
| **Identity & RBAC** | `/api/v1/auth/*` (login, refresh, logout, profile), `/api/v1/users/*`, `/api/v1/roles/*`, `/api/v1/departments/*` |
| **Tenant Control Plane** | `/api/v1/saas/api-keys`, `/api/v1/saas/webhooks`, `/api/v1/saas/workspaces/invites`, `/api/v1/saas/jobs/:id`, `/api/v1/saas/tenants/{suspend,export}`, `/api/v1/auth/oidc/:provider/*` |
| **Files & Resumable Multipart** | `PUT /api/v1/files?key=...` (binary or `multipart/form-data`), `GET` / `HEAD /api/v1/files?key=...` (`Accept-Ranges: bytes`, `206`/`416`), `DELETE /api/v1/files?key=...`, `POST /api/v1/files/multipart/init`, `PUT /api/v1/files/multipart/:uploadId/parts/:partNumber`, `POST /api/v1/files/multipart/:uploadId/complete`, `DELETE /api/v1/files/multipart/:uploadId` |
| **Billing & AI/Chat** | `/api/v1/billing/*` (plans, subscriptions, invoices, refunds, payment webhooks), `/api/v1/ai/models`, `/api/v1/chat/*` (SSE streaming) |

---

## Configuration & Security Defaults

Review `backend/config/application.yaml` and supply at minimum:

```bash
export CNETBOOT_DATABASE_PASSWORD='replace-me'
export CNETBOOT_JWT_SECRET='replace-with-at-least-32-high-entropy-bytes'
export CNETBOOT_VAULT_KEY='replace-with-at-least-32-high-entropy-bytes'
```

- **`CNETBOOT_PROFILE=dev_memory`** (default): relaxed local development defaults.
- **`CNETBOOT_PROFILE=prod_durable`**: fail-closed boot preflight rejects weak JWT secrets (< 32 bytes), wildcard CORS `*`, and non-durable wiring before listening.
- **AI is opt-in**: an empty `llm.providers` list cleanly disables AI endpoints while keeping all other platform services operational. See `backend/config/llm.providers.example.yaml`.

---

## Repository Layout

```text
.github/workflows/  CI (live MySQL 8.4 + Redis 7, ASan/UBSan, Windows MSVC) & v* Release
backend/
  bootstrap/        Module catalog, composition root, CLI (serve / doctor / export / version)
  config/           application.yaml & llm.providers.example.yaml
  framework/        Core utilities, DB retry, storage, MQ, scheduler, web engine, security
  modules/
    system/         RBAC, departments, users, JWT/Redis identity
    tenant/         SaaS control plane, file/multipart routes, webhooks, API keys, OIDC/SSO
    billing/        Double-entry ledger, subscriptions, Stripe / Alipay / WeChat Pay v3
    ai/             Multi-provider model catalog & gas-metered LLM service
    chat/           Provider-neutral multi-turn SSE conversations
  migrations/       MySQL SQL migrations (V001-V010)
  testing/          Unit, contract, wiring, MQ broker, and mandatory architecture gate tests
deploy/monitoring/  Prometheus scrape/alert configs & provisioned Grafana dashboard
script/             Linux/WSL & Windows build scripts, chaos_verify.sh, soak_test.js
3rdparty/cnetmod/   Pinned cnetmod Git submodule
AGENTS.md           Authoritative engineering & style guide for contributors and AI agents
```

---

## CI/CD & Releases

- **`build.yml`** runs on every push and pull request to `main` / `develop`:
  - **`linux-clang`**: Clang 23 + live `mysql:8.4` & `redis:7-alpine` services, full `ctest` (0 skipped on identity/session DB tests), `--version`, `doctor`, and live `serve` → `/health/ready` → `SIGTERM` graceful exit check.
  - **`linux-asan-ubsan`**: parallel Clang 23 AddressSanitizer + UndefinedBehaviorSanitizer build & test pass.
  - **`windows-msvc`**: MSVC x64 + Ninja build, architecture gate, and `ctest`.
- **`release.yml`** runs on `v*` tags: builds the full-protocol `cnetboot_server` binary, runs `export-artifacts`, computes `SHA256SUMS.txt`, and publishes the Linux x86_64 bundle + OpenAPI/TypeScript SDK/RBAC SQL assets to GitHub Releases.

---

## Extending cnetBoot

1. Read [`AGENTS.md`](AGENTS.md) and `3rdparty/cnetmod/AGENTS.md` before adding new modules.
2. Add each new bounded context under `backend/modules/<domain>/` using peer layers: `controller/`, `dto/`, `service/`, `domain/`, `mapper/`.
3. Reuse `api_router`, `resource_builder`, `object_storage`, `outbound_http_client`, and `cnetmod` primitives instead of reimplementing infrastructure.
4. Keep `cnetboot_architecture_gate` green on every change.
