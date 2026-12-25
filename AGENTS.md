# cnetBoot Repository Instructions

## Mandatory AI startup

Before searching, designing, or changing code, an AI agent must:

1. Read this file in full.
2. Initialize `3rdparty/cnetmod` when necessary.
3. You must read the latest `3rdparty/cnetmod/AGENTS.md` in full. It is authoritative for cnetmod APIs, modules, concurrency, security, ORM, Redis, HTTP, SSE, AI, observability, and build rules.
4. Read the relevant upstream `skill/**/*.md` files named there.
5. Verify the exact cnetmod revision consumed by this repository; never guess APIs from memory.

If the submodule or its instructions are missing, report it. Do not recreate framework capabilities inside cnetBoot.

## Product boundary

cnetBoot is an international, general-purpose C++23 SaaS backend starter built on cnetmod. It is not a vertical-industry application.

The built-in bounded contexts (`allowed_modules` in `backend/testing/framework_layering_boundaries.cpp`) are:

- `system`: RBAC (users, roles, permissions, menus, departments, data scopes) and identity (login, JWT verification, Redis sessions, refresh, revocation, abuse protection);
- `ai`: extensible multi-provider LLM dialects (`provider_dialect`), catalogs, explicit model registration, and `cnetmod::async_generator` event streaming;
- `chat`: conversations, messages, categories, reference context, and sync/SSE streaming generation;
- `tenant`: multi-tenant control plane, tenant capsules, API keys, webhooks, OIDC/SSO, workspaces, and async jobs;
- `billing`: integer-only double-entry money ledger, multi-channel payment rails (Alipay/WeChat/Stripe), subscriptions, invoices, refunds, and reconciliation.

Never add vertical-industry algorithms, entities, prompts, samples, cache keys, errors, routes, tables, DTOs, permissions, or roles. Repository-owned source, tests, migrations, configuration, scripts, and documentation (including this file) must be **100% English-only** (zero CJK characters). The nested cnetmod submodule follows its own repository rules.

New product domains belong in `backend/modules/<bounded-context>/`, must be registered in `allowed_modules` in `backend/testing/framework_layering_boundaries.cpp`, and are wired explicitly by an Application module. Foundation modules must not depend on added product domains.

## Architecture & layering

`backend/bootstrap/` is the only composition root. Only it may read top-level configuration, declare typed options, register implementations, choose lifetimes, and connect bounded contexts.

Business code must not depend on `application_runtime`, use runtime as a service locator, or use two-phase `attach()` initialization. Inject dependencies through constructors or explicit factories. Missing dependencies must fail Application construction before traffic is accepted.

Each business module uses sibling directories:

```text
controller/  HTTP routes and transport adaptation (thin, api_router / resource_engine)
dto/         request/response DTOs and transport projections
service/     named use cases, transactions, and orchestration
domain/      entities, value objects, rules, and ORM records (*_record.cppm)
mapper/      repository implementations, XML, and persistence mapping
```

Dependency direction is `controller -> service -> domain <- mapper`; `bootstrap` may depend on all layers only for composition.

- Controllers parse transport input, invoke one use case, and return a typed result. No SQL, permission algorithms, cache policy, or multi-component orchestration.
- DTOs belong in `dto/`, never `controller/*_dto.cppm`.
- ORM records belong in `domain/`, never `mapper/`.
- Mappers handle persistence and conversion and must not hold runtime objects.
- Services use domain names. `batch_service`, `common_service`, `base_service`, `manager_service`, and `helper_service` are forbidden.
- Shared HTTP, time, crypto, encoding, security, observability, and SaaS spine facilities belong in `backend/framework/`.
- `.cppm` exports interfaces; non-template implementation belongs in matching `.cpp` files.

## Canonical Web & Controller Patterns (Mandatory)

Follow these exact patterns so every controller in the repository stays uniform, concise, and free of ad-hoc boilerplate:

### 1. Always use `api_router` (`cnetboot.framework.web.api_router`)

Never call `routes.get/post/patch/del` directly for standard JSON endpoints, never duplicate `openapi->add_operation(...)` manually, and never write repetitive `if (!res) { respond_error(...); co_return; } respond_document(...);` boilerplate.

- **Tenant-scoped routes** (auto-extracts `tenant_scope` from `tenant_capsule_store`):
  - `api.post<ReqDto>(spec, handler)` -> handler returns `task<typed_api_result<RespDto>>` or `task<api_result>`
  - `api.get(spec, handler)` / `api.del(spec, handler)`
- **Request-scoped routes** (no `tenant_capsule_store` required):
  - `api.get_json(spec, handler)`
  - `api.post_json<ReqDto>(spec, handler)` / `api.post_json(spec, handler)`
  - `api.patch_json<ReqDto>(spec, handler)`
  - `api.del_json(spec, handler)`
- **Escape hatches** (SSE streaming, signed webhooks, custom middleware wrappers like `require_self_or_permission`):
  - `api.raw_get(spec, handler)` / `api.raw_post(spec, handler)`
  - Use `api_router::adapt_json(handler)` when wrapping a `task<typed_api_result<T>>` handler with `security::require_self_or_permission(...)`.
- **Typed return values (zero hand-written `to_document`)**:
  - Return `cnetmod::task<web::typed_api_result<MyRespDto>>` directly — `api_router` serializes aggregate DTOs automatically (via `cnetmod::json::write` with zero-macro PFR fallback) and reflects both `ReqDto` and `RespDto` into OpenAPI 3.1 JSON Schema at compile time.
  - Return `cnetmod::task<web::typed_api_result<void>>` for delete/ack endpoints — automatically responds `{"success": true}`.

### 2. Extensible zero-macro DTO validation (`dto.validate(v)`) + RFC 9457

Put a `void validate(cnetboot::framework::web::validator& v) const` member function directly on request DTOs. Built-in rules (`required`, `length`, `range`, `one_of`, `email`) can be freely extended with custom domain rules or cross-field invariants via `v.check(field, rule, condition, message)`:

```cpp
struct signup_request
{
    std::string email;
    std::int64_t seats{};
    std::int64_t start_at_ms{};
    std::int64_t end_at_ms{};

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.email("email", email)
            .range("seats", seats, 1, 1000)
            .check("end_at_ms", "after_start", end_at_ms > start_at_ms,
                "end_at_ms must be greater than start_at_ms");
    }
};
```

- `api_router` automatically detects and runs `dto.validate(v)` after JSON decoding and responds with HTTP `400` + `Content-Type: application/problem+json` (RFC 9457 Problem Details with field-level `errors: [{field, rule, message}]`).
- Reusable custom validators should be small helper functions taking `(validator&, ...)` inside the owning module or `framework/web/validation` — never scatter ad-hoc `if (...) respond_error(...)` checks across controllers.
- Do not write free `validate()` functions inside anonymous namespaces (C++23 module ADL cannot see them).

### 3. Composable declarative CRUD (`cnetboot.framework.web.resource_engine`)

For standard or evolving multi-tenant CRUD entities, define a ~15-line compile-time policy `Spec` using `web::fields<&entity::...>` and compose via `web::resource<Spec>(api, store)`:

```cpp
struct flag_spec
{
    using entity = flag_record;
    static constexpr std::string_view base_path = "/api/v1/saas/flags";
    static constexpr std::string_view tag = "flag";
    static constexpr std::string_view perm_prefix = "saas:flag";
    static constexpr auto id_field = &entity::id;
    static constexpr auto tenant_field = &entity::tenant_id;
    static constexpr auto readable   = web::fields<&entity::id, &entity::key, &entity::enabled>;
    static constexpr auto writable   = web::fields<&entity::key, &entity::enabled>;
    static constexpr auto filterable = web::fields<&entity::key, &entity::enabled>;
};

web::resource<flag_spec>(api, store)
    .override_list(my_xml_mapper_search)              // Optional: swap list to XML mapper
    .override_delete(my_soft_delete_with_outbox)      // Optional: swap delete to soft-delete
    .member_action<approve_req>("POST", "/:id/approve", "approve", handle_approve)
    .collection_action("GET", "/stats", "read", handle_stats)
    .mount();
```

- Compile-time `static_assert` forbids placing `tenant_field` or `id_field` in `writable`.
- `writable` enforces a field-level firewall against mass assignment; `readable` prevents leaking sensitive fields; `tenant_field` enforces row-level security (RLS) across all 5 CRUD operations and `member_action` entity preloading.
- Implement the `web::resource_store<Store, Entity, IdT>` concept to back a resource with `managed_repository<Entity>`, XML `mapper_registry`, Redis cache, or any hybrid store.

### 4. Global OpenAPI singleton, TypeScript SDK & RBAC auto-sync

- Always pass the global `cnetboot::framework::web::openapi_builder` singleton from `context.components` into every module's `declare_*_routes(..., openapi)` so all 5 modules feed:
  - `GET /openapi.json` (OpenAPI 3.1 spec with compile-time reflected schemas)
  - `GET /openapi/client.ts` (zero-dependency strongly-typed TypeScript SDK via `emit_typescript_sdk`)
  - `GET /docs` (interactive API reference via `render_docs_html`)
- Use `cnetboot.framework.security.permission_sync` (`extract_permission_catalog`, `verify_route_security`, `render_permission_seed_sql`, `sync_permissions`) so RBAC permissions stay synchronized with registered routes.

## Persistence Citizen Hierarchy (Strict Priority)

Always respect the three-tier persistence hierarchy:

1. **First-class citizen — `CNETMOD_MODEL` ORM Entities + `managed_repository<T>`**:
   - Define entities in `modules/<ctx>/domain/*_record.cppm` with `CNETMOD_MODEL` / `CNETMOD_FIELD`.
   - Use `managed_repository<T>` (`save`, `save_or_update`, `find_by_id`, `list(query_wrapper)`).
   - Always pass compile-time member pointers to `query_wrapper`: `query.eq(&Record::tenant_id, tid)` — string column names are deprecated.
2. **Second-class citizen — XML Mappers (`mapper/*.xml` + `mapper_registry`)**:
   - Use XML mappers when semantics exceed single-table ORM (multi-table JOINs, complex aggregations, window functions, complex dynamic filters).
   - Never duplicate predicates already injected by ORM/tenant/logical-deletion interceptors.
   - Pairs seamlessly with `resource_engine` via `.override_list(...)` or a custom `resource_store`.
3. **Third-class citizen (last resort only) — Parameterized Raw SQL**:
   - Use `cnetmod::mysql::with_params(...)` only when neither ORM nor XML can express the query.
   - Never concatenate untrusted strings into SQL and never use raw SQL for standard entity CRUD/upserts.

**Migrations & timestamps**:
- Migrations are append-only (`V00x__<name>.sql`); never rewrite released migration history.
- Store MySQL `DATETIME(6)` as UTC wall-clock values or `BIGINT` UTC epoch milliseconds (`now_ms()`); avoid session-time-zone SQL functions.

## Platform Extensibility Contracts

When extending the platform with new integrations or cross-cutting capabilities, plug into the existing seams instead of inventing parallel mechanisms:

- **AI Providers (`modules/ai/service/model/provider_dialect`)**: Implement a `provider_dialect` and register it in `provider_dialect_registry`. Never hardcode provider allow-lists or brittle legacy model-name heuristics. Support `thinking` / `reasoning_effort` / `service_tier` (fast mode) declaratively; stream via `cnetmod::async_generator<std::variant<...>>` and `sse_writer`.
- **Payment Rails (`modules/billing/service/payment_rail`)**: Implement `payment_rail` with an injectable `http_transport` for deterministic testing. Verify real cryptographic signatures via `cnetboot.framework.crypto` / BoringSSL, feed all push webhooks and pull reconciliations through `billing_engine::ingest_fact` / `reconcile_open_invoices`, and record all balances in `money_ledger` using **strict `std::int64_t` integer minor units** (zero floating-point math).
- **Object Storage & Secrets**: Persist blobs through `cnetboot.framework.storage.object_storage` (`s3_object_storage` with AWS SigV4). Protect tenant credentials/BYOK keys via `cnetboot.framework.security.secret_vault` (AES-256-GCM with tenant-bound AAD and `rewrap` key rotation).
- **Async Events, Realtime & Graceful Shutdown**: Publish domain events through `event_spine` + transactional `outbox`; fan out cross-instance live updates via `realtime_hub`; run background work through `async_job_runner` wired to `drain_tracker` for zero-drop graceful shutdown.
- **Error Codes (4-file contract)**: Adding a new error code must update (1) `error_code.cppm` enum, (2) `error_code.cpp` registry, (3) `backend/contracts/error_codes.yaml`, and (4) error contract tests together.

## Reuse Shared Primitives — Never Re-Implement

Before writing any utility, check `backend/framework/` and `3rdparty/cnetmod`:

| Concern | Canonical API | Forbidden Pattern |
| --- | --- | --- |
| Clocks & UTC ISO-8601 | `cnetboot.framework.time`: `now_ms()`, `now_sec()`, `iso8601_utc()` | Local `system_now_ms()` / `now_sec_clock()` helpers |
| Hex & constant-time compare | `cnetboot.framework.encoding`: `to_hex`, `from_hex`, `constant_time_equal` | Hand-written hex loops or `==` on secrets/HMACs |
| SHA-256 / HMAC / Base64 | `cnetboot.framework.crypto`: `sha256_bytes`, `sha256_hex`, `hmac_sha256`, `hmac_sha256_hex`, `base64_encode`, `base64_decode` | Software SHA-256 or duplicated BoringSSL wrappers |
| HTTP Edge & Observability | Native `cnetmod` middleware: `recover`, `request_id`, `http::tracing::tracing_middleware`, `metrics_middleware`, `metrics_handler`, `access_log`, `cors`, `body_limit` | Re-implementing CORS, metrics, tracing, or panic recovery in cnetBoot |
| Money / Billing / Gas math | Strictly integer `std::int64_t` (minor units / cents and basis points `bps`, `10000 = 1.00x`) | Any `double` or `float` in money, ledger, refund, or gas metering |
| Persistence priority | 1st: `CNETMOD_MODEL` + `managed_repository<T>` (`save_or_update`, `query.eq(&T::field, val)`); 2nd: XML mapper; 3rd: parameterized SQL only if ORM/XML cannot express it | Embedding raw SQL strings for standard CRUD or passing string column names to `query_wrapper` |
| AI providers & streaming | Extensible `provider_dialect` registry + `cnetmod::async_generator<std::variant<...>>` + `sse_writer` | Hardcoded provider `if/else` lists or legacy model-name heuristics |
| E2E HTTP testing | `cnetboot.framework.web.test_client` (`web::test_client{routes, chain}`) | Opening real TCP sockets just to test middleware/routing/auth |

## Prefer cnetmod

Check current cnetmod instructions and source before adding infrastructure. Prefer upstream repositories, ORM/XML facilities, logical deletion, automatic fill, tenant/data scopes, Redis templates, pool timeouts, pipelines, JWT middleware, endpoint metadata, optional authentication, authorization, routers, 405 handling, body limits, rate limiting, SSE, cancellation, timeout handling, event-loop restoration, chat models, file I/O, durability, observability/OTLP, and executor offload.

If a gap is framework-generic, implement it in cnetmod and update its skill documentation and generated `AGENTS.md`. Do not hide it behind a cnetBoot resolver, wrapper, service locator, or error-string parser.

## Identity, Redis, and concurrency

- JWT issuer, secret, lifetimes, and Redis session settings come from typed YAML/environment configuration.
- Protected requests validate both JWT (or pre-bound `current_user` from `api_key_auth_middleware`) and Redis session state.
- Redis acquisition respects pool timeout. Authentication failures are explicit; optional caches degrade quickly.
- Login limits use trusted-proxy client resolution.
- Password hashing uses cnetmod security APIs only.
- Use `cnetmod::task<T>` and `co_await`; never block an event-loop thread.
- Offloaded work resumes on the request's event loop. Request sockets, SSE streams, and scoped repositories stay on their owner loop.
- Coroutine paths use cnetmod locks/semaphores, not blocking standard synchronization.

## C++23 & Hard-Won Pitfalls (Read Carefully)

Follow these exact rules to avoid subtle C++23 module and library pitfalls already encountered in this codebase:

1. **NEVER brace-initialize `cnetmod::json::document{scalar}`**:
   - `cnetmod::json::document{true}` or `document{42}` invokes the `std::initializer_list` constructor and produces JSON arrays `[true]` / `[42]`!
   - Always use parentheses for scalars/null: `cnetmod::json::document(value)` and `cnetmod::json::document(nullptr)`.
2. **Dynamic keys in `cnetmod::json::object`**:
   - `cnetmod::json::object({...})` initializer keys expect `const char*` literals. Assign runtime `std::string` keys via `obj[key] = value;`.
3. **Reading typed values from `cnetmod::json::document`**:
   - Use `cnetmod::json::from_document<T>(node)` (e.g., `std::string`, `bool`, `std::int64_t`) — do not assume `.get_string()` or `.is_bool()` exist.
4. **C++23 Module ADL Isolation**:
   - Templates defined in exported modules cannot find free functions declared in an anonymous namespace in another TU via ADL. Prefer member functions (`dto.validate(v)`) or named namespaces for DTOs passed into `api_router` / `resource_engine`.
5. **Designated initializer ordering (`-Wreorder-init-list`)**:
   - Clang 23 warns if designated initializers do not match struct field declaration order. Keep builds at **0 warnings**.
6. **`cnetmod::http::request_context` exact APIs**:
   - Per-request scoped objects: `req.scope().bind(std::make_shared<T>(...))` and `req.scope().find<T>()` (there is no `set_user_data`).
   - Setting response headers: `req.resp().set_header(name, value)` (there is no `req.set_header`).
   - `cnetboot::security::current_principal(req)` takes non-`const` `request_context&`.
   - `cnetmod::http::tracing::completed_span` exposes `span.elapsed` (not `span.duration`).
   - `cnetmod::http::router::endpoints()` exposes `endpoint->metadata.find<cnetmod::http::required_permissions>()`.
7. **ORM `query_wrapper` & `managed_repository`**:
   - Always use member pointers: `query.eq(&Record::field, val)` (string column names are deprecated).
   - Use `repo.save_or_update(row)` for upserts.
8. **Modules & headers**:
   - Use C++23 Modules and `import std;`; do not add standard-library `#include`s.
   - Prefix standard-library names with `std::` and directly import every used cnetmod module.
   - Use `std::expected`, registered errors (`backend/contracts/error_codes.yaml`), and cnetmod logger.
   - Environment variables use `CNETBOOT_`.
9. **Windows PowerShell 5.1**:
   - Never use `&&` or `||` in PowerShell 5.1 commands; use `;` and check `$LASTEXITCODE`.

## Required workflow and gates

1. Read these rules and current cnetmod instructions.
2. Inspect Git state and preserve user changes.
3. Place changes in cnetmod, framework, module, or bootstrap according to ownership.
4. Update interfaces, implementations, CMake, configuration, migrations, contracts, tests, and docs together.
5. After a cnetmod revision change, prebuild/install cnetmod before building the backend.
6. Run mandatory gates, complete builds (**0 compiler warnings**), and full `ctest` suites. Do not commit failed builds.
7. Run `git diff --check` and verify zero generated output, secrets, personal paths, non-English text, or vertical-domain material.

`cnetboot_framework_layering_boundaries` rejects unregistered modules, non-English repository text, vertical vocabulary, misplaced DTOs/records, ambiguous services, leaked provider types, and missing required boundaries. `cnetboot_architecture_gate` remains an `ALL` target in local and GitHub Actions builds.

Build cnetmod from bundled source without vcpkg, then consume its installed CMake package:

```powershell
powershell -ExecutionPolicy Bypass -File script/windows_3rdparty_build.ps1 -Config Release
powershell -ExecutionPolicy Bypass -File script/windows_build.ps1 -Config Release -BuildTests
```

```bash
./script/wsl_clang_3rdparty_build.sh Release
CNETBOOT_BUILD_TESTING=ON ./script/wsl_clang_build.sh Release
```

For fast incremental iteration in WSL2 after initial configure:

```bash
cmake --build backend/build-clang -j8 && ctest --test-dir backend/build-clang --output-on-failure -j8
```

Install prefixes are `3rdparty/windows/` and `3rdparty/wsl-clang/`; build/install output is never committed. Real MySQL/Redis and tenant/security changes require real-service success, failure, timeout, concurrency, revocation, deletion, cross-tenant, and hierarchy tests. Report skipped tests explicitly.

## Pre-commit checklist

- [ ] Current `3rdparty/cnetmod/AGENTS.md` and relevant skills were read.
- [ ] cnetmod was prebuilt after revision changes.
- [ ] New endpoints use `api_router` or `resource_engine` and receive the global `openapi_builder`.
- [ ] Shared `time`, `encoding`, `crypto`, and native `cnetmod` middleware were reused (no duplicated helpers).
- [ ] Zero floating-point math in billing/money/gas paths.
- [ ] Architecture gate passed (`cnetboot_framework_layering_boundaries`).
- [ ] WSL2 Clang 23 build succeeded with **0 warnings** and full CTest passed; skips are reported.
- [ ] `git diff --check` passed.
- [ ] Repository-owned text is 100% English-only and domain-neutral.
- [ ] No secrets, generated files, build output, or personal paths are staged.
