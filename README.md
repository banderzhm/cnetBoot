# cnetBoot

[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](https://github.com/the-shop/mitnc/blob/main/LICENSE)

cnetBoot is a reusable C++23 multi-tenant SaaS backend platform built on cnetmod. It provides a
self-verifying, single-binary application foundation:

- RBAC for users, roles, permissions, departments, and dual-axis pyramid data scopes;
- JWT and Redis sessions with login, refresh, revocation, idle renewal, and brute-force protection;
- multi-tenant control plane (tenant capsules, API keys, AES-256-GCM secret vault, signed webhooks,
  OIDC/SSO, compliance export/suspension, and local/S3 object storage);
- integer-only double-entry billing engine with Stripe, Alipay, and WeChat Pay v3 payment rails;
- unified SSRF-guarded outbound HTTP client, transactional outbox relay, distributed scheduler,
  and graceful SIGTERM draining;
- explicitly enabled multi-provider, multi-model, multi-key AI integration with transparent gas metering;
- provider-neutral multi-turn chat, OpenAPI 3.1 reflection, and offline TypeScript SDK emission.

The repository intentionally contains no industry-specific algorithms, workflows, entities,
prompts, or vocabulary. Applications add their own bounded contexts under
`backend/modules/<business>/` without coupling them back into core modules.

## Repository layout

```text
backend/
  bootstrap/        Application modules, single composition root, and CLI subcommands
  framework/        Errors, config, security, audit, outbox, storage, outbound HTTP, web engine
  modules/
    system/         RBAC and identity use cases
    ai/             Model catalog, provider selection, and metered LLM service
    chat/           Generic conversations and messages
    tenant/         Multi-tenant control plane, API keys, webhooks, OIDC/SSO
    billing/        Subscriptions, invoices, refunds, ledger, and payment rails
  migrations/       MySQL migrations (V001-V010)
  testing/          Contract, architecture gate, and component tests
3rdparty/
  cnetmod/          Pinned cnetmod Git submodule
script/             Windows/WSL build scripts and prod_smoke_restart.sh certification
```

## Single-binary CLI & Docker production stack

```bash
cnetboot_server serve --config backend/config/application.yaml
cnetboot_server doctor --config backend/config/application.yaml --profile prod_durable --json
cnetboot_server export-artifacts --out ./dist-artifacts

# Full MySQL + Redis + MinIO + cnetBoot stack + restart smoke certification:
./script/prod_smoke_restart.sh
```

Business modules use peer Spring-style layers: `controller/`, `dto/`, `service/`, `domain/`,
and `mapper/`. DTOs do not live under controllers, ORM records live in the domain layer, and
mappers only implement persistence boundaries.

## Configuration

Review `backend/config/application.yaml` and provide at least:

```bash
export CNETBOOT_DATABASE_PASSWORD='replace-me'
export CNETBOOT_JWT_SECRET='replace-with-at-least-32-characters'
```

AI is explicitly disabled when `llm.providers` is empty, while the rest of the service remains
available. See `backend/config/llm.providers.example.yaml` to enable it. `ai_module` explicitly
registers model capabilities; merely adding a configuration file or route never enables AI.

## Fetch dependencies

Clone with the pinned cnetmod submodule:

```bash
git clone --recurse-submodules --shallow-submodules https://github.com/banderzhm/cnetBoot.git
# For an existing checkout:
git submodule update --init --depth 1 -- 3rdparty/cnetmod
```

cnetBoot never reads cnetmod from a sibling workspace and does not use vcpkg. The prebuild
scripts build cnetmod and its required bundled dependencies from `3rdparty/cnetmod`, then install
an isolated CMake package for this repository. Dependencies for disabled components, such as
PostgreSQL and Raft, are not fetched.

## WSL / Clang build

```bash
./script/wsl_clang_3rdparty_build.sh
CNETBOOT_BUILD_TESTING=ON ./script/wsl_clang_build.sh
ctest --test-dir backend/build-clang --output-on-failure -j2
```

The first command is mandatory and installs cnetmod into `3rdparty/wsl-clang`. The backend build
only consumes that package and fails clearly when it is missing; it never falls back to another
cnetmod checkout.

## Windows / MSVC build

```powershell
.\script\windows_3rdparty_build.ps1
.\script\windows_build.ps1 -BuildTests
ctest --test-dir backend/build-windows -C Release --output-on-failure
```

Windows uses MSVC with Ninja and installs cnetmod into `3rdparty/windows`. The default cnetmod
build concurrency is one to control peak C++ Modules memory usage; pass `-Jobs` when the machine
has enough capacity. WSL defaults to two jobs and accepts `CNETBOOT_JOBS` as an override.

`cnetboot_architecture_gate` is a mandatory `ALL` target, so every default backend build validates
layering, naming, the local cnetmod layout, internationalized source contracts, and build scripts.
GitHub Actions executes the same prebuild, backend build, architecture gate, and tests on Linux
and Windows for `main` and `develop` pushes and pull requests.

## Extension rules

1. Add each business capability as a named module; avoid generic names such as `batch_service`
   and `common_service`.
2. Controllers adapt protocols, services orchestrate use cases, and domains own entities and rules.
3. Prefer cnetmod Application, ORM, JWT, SSE, Redis, and AI capabilities instead of rebuilding
   infrastructure in the application.
4. Run `cnetboot_framework_layering_boundaries` after architecture changes. It rejects vertical
   business vocabulary, invalid directories, anti-layer naming, and non-internationalized literals.
