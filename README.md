# cnetBoot

English | [Chinese (zh-CN)](README.zh-CN.md)

[![CI](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml/badge.svg)](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](https://isocpp.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

**A ready-to-ship, single-binary C++23 multi-tenant SaaS backend foundation built on [`cnetmod`](https://github.com/banderzhm/cnetmod).**

---

## Positioning

Building a real SaaS backend usually means spending months on plumbing—authentication, permissions, tenant isolation, billing, file uploads, async queues, and monitoring—before writing the first line of business logic.

**cnetBoot gives you that entire foundation out of the box in one clean C++23 binary:**
- **Not tied to any vertical industry**: no domain-specific bloat—just a reusable commercial backend core.
- **Native performance with familiar structure**: C++23 speed and low memory footprint, paired with clean Spring-style modular layering.
- **Production-first**: ships with startup self-checks, observability dashboards, load-testing scripts, and automated CI/CD.

---

## What It Can Do Out of the Box

### 1. Users, Organizations & Access Control
- HTTP endpoints list users and roles and resolve user permissions. Department management and hierarchy traversal are available through the service layer.
- Strict multi-tenant isolation and hierarchical data visibility out of the box.
- Login, session refresh, revocation, brute-force protection, and enterprise SSO (OIDC).

### 2. Multi-Tenant Operations & Commercial Billing
- Tenant lifecycle controls: onboarding, API keys, signed webhooks, compliance data export, and tenant suspension.
- Built-in plans, subscriptions, invoices, refunds, and ledger accounting.
- Ready-to-enable payment integrations for **Stripe**, **Alipay**, and **WeChat Pay**.

### 3. File Storage & Large File Transfers
- Works immediately with **local disk storage** (no cloud OSS required) and switches seamlessly to **S3 / MinIO / Cloudflare R2**.
- Built-in **resumable multipart upload** and **breakpoint/Range download** for large files, with automatic cleanup of abandoned uploads.

### 4. Opt-In AI & Multi-Turn Chat
- Multi-provider, multi-model, multi-key AI routing with built-in usage metering.
- Generic multi-turn streaming chat ready to plug into your product.
- Completely disabled by default when no providers are configured—zero overhead if you don't need AI.

### 5. Async Jobs & High Availability
- Distributed scheduled jobs and pluggable async messaging (**Outbox, Redis Streams, RabbitMQ, Kafka, MQTT**).
- Automatic recovery from transient database or broker hiccups and graceful shutdown without dropping active requests.

### 6. Developer & Ops Productivity
- **One binary, multiple modes**: run the server, diagnose configuration before deployment (`doctor`), or export OpenAPI docs, TypeScript SDK, and RBAC SQL offline (`export-artifacts`).
- **Turnkey monitoring & load testing**: spin up Prometheus + a prebuilt Grafana dashboard in one command, and verify stability with the bundled `k6` script.

---

## Who Is It For?

- Teams and solo builders who want **C++ performance and low hosting cost** for a SaaS product, enterprise backend, or AI application without rebuilding common platform infrastructure from scratch.

---

## Quick Start

### 1. Clone

```bash
git clone --recurse-submodules --shallow-submodules https://github.com/banderzhm/cnetBoot.git
cd cnetBoot
```

### 2. Build

**Linux / WSL2 (Clang 23)**
```bash
./script/wsl_clang_3rdparty_build.sh
CNETBOOT_BUILD_TESTING=ON ./script/wsl_clang_build.sh
```

**Windows (MSVC)**
```powershell
.\script\windows_3rdparty_build.ps1
.\script\windows_build.ps1 -BuildTests
```

### 3. Run

```bash
# Required minimum secrets
export CNETBOOT_DATABASE_PASSWORD='cnetboot_dev_password'
export CNETBOOT_JWT_SECRET='replace-with-at-least-32-characters'
export CNETBOOT_VAULT_KEY='replace-with-at-least-32-characters'

# Start MySQL + Redis + cnetBoot (add --profile monitoring for Grafana on :3000)
docker compose up -d

# Or run the local binary directly
./backend/build-clang/cnetboot_server doctor --config backend/build-clang/application.yaml
./backend/build-clang/cnetboot_server serve --config backend/build-clang/application.yaml
```

---

## Adding Your Own Business Modules

Add your domain under `backend/modules/<your_module>/` without modifying the core framework.
See [`AGENTS.md`](AGENTS.md) for the complete architecture rules and contributor guide (for both humans and AI coding assistants).
