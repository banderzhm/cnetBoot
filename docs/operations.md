# Build profiles and recovery

Select a catalog with the CMake cache variable CNETBOOT_SERVER_PROFILE. Build the cnetboot_server target to avoid compiling independent examples and modules.

| Profile | Included modules |
| --- | --- |
| full | Kernel, tenant, billing, identity, AI and chat |
| saas | Kernel, tenant, billing and identity |
| kernel | Platform infrastructure and management endpoints, no built-in business routes |

Use the application.yaml generated in the selected build directory. CMake removes options for unused modules. Kernel retains the infrastructure services and an empty migration directory. The SaaS profile excludes the chat mapper and V005. Use a clean build directory the first time you upgrade from a build that predates the resource manifest. Its business catalog is empty. The full SaaS preflight and business middleware do not run in this mode.

```sh
cmake -S backend -B backend/build-clang -DCNETBOOT_SERVER_PROFILE=saas
cmake --build backend/build-clang --target cnetboot_server
```

## Container deployment

Initialize the cnetmod submodule and its dependencies using script/wsl_clang_3rdparty_build.sh before a Docker source build. The Dockerfile builds for epoll so Docker can keep its default syscall policy. The native build keeps the normal backend selection. Compose uses mysql, redis and s3 service names. Use explicit production credentials, storage and allowed origins before enabling prod_durable. Configure S3 or set storage.persistent_volume to true only after mounting persistent storage at storage.local_root. This is an operator declaration. The offline doctor cannot prove mount durability or S3 connectivity. Compose defaults are intended for local development.

For offline packaging use a trusted Linux build on the target architecture. Use fresh build and install directories when changing the I/O backend. The offline image contains the linked libraries, curl, the CA bundle and generated runtime assets.

```sh
CNETBOOT_EPOLL_ONLY=1 CNETBOOT_FRESH=1 bash script/wsl_clang_3rdparty_build.sh
CNETBOOT_FRESH=1 bash script/wsl_clang_build.sh
bash script/package_linux_image.sh backend/build-clang cnetboot:local
bash script/compose_smoke.sh cnetboot:local
```

The smoke test creates a unique disposable Compose project without published ports. It validates readiness, metrics, repeated V014 execution, container replacement, Redis persistence, RDB integrity and a SQL restore in a separate database. Only the isolated test volumes are removed.

## Backup and restore

Pause business writes and background workers for a consistent snapshot. Run the following from the Compose project root with a new destination. The account needs read access to the database and containers.

```sh
bash script/backup_compose.sh /secure/backups/boot-$(date +%Y%m%d-%H%M%S)
```

Keep encrypted copies off host. Back up external object storage and secret material separately. Validate SHA256SUMS before importing the SQL dump into an empty database. Restore application files under /app/data with UID 10001. Stage Redis recovery in a fresh volume using the validated RDB with AOF disabled for the first load, then enable AOF and verify persistence before restarting. Review stale sessions, leases and pending payments before resuming traffic. See [billing recovery](billing-recovery.md).

## Operations

Scrape /metrics and inspect cnetboot_outbox_probe_ok alongside the pending, processing, dead letter and overdue gauges. Scheduler counters distinguish lock contention from job errors. Cache maintenance runs locally on each billing instance every minute. The default history target is 10000 per projection and 2048 deduplication entries. Open invoices, outstanding refunds, active subscriptions and in-flight work may exceed those targets. The durable ledger remains authoritative. In-memory ledger entries are recent history after trimming, while aggregate balances are retained.

## External service modules

Generate a CMake subproject in an unused directory.

```sh
python script/new_module.py sample_extension --out extensions/sample_extension
```

The generated project puts `echo_dto.cppm`, `echo_service.cppm` and
`echo_controller.cppm` in the dto, service and controller packages under
`modules/sample_extension/`. Place XML files in `modules/sample_extension/mapper/`
and migrations under `migrations/`. The host entry point stays in main.cpp.

Use a configured backend build with the cnetmod SDK. Enable external projects with CNETBOOT_EXTENSIONS and launch the generated server from its binary directory.

```sh
cmake -S backend -B backend/build-clang -DCNETBOOT_SERVER_PROFILE=kernel -DCNETBOOT_EXTENSIONS="$PWD/extensions/sample_extension"
cmake --build backend/build-clang --target sample_extension_server
cd backend/build-clang/extensions/sample_extension
./sample_extension_server modules
./sample_extension_server doctor
./sample_extension_server serve
```

The helper generates a kernel application.yaml plus mapper and migrations directories. Supply the database password and JWT secret through the environment as for the main server. The sample anonymous echo endpoint is for smoke tests. Apply the appropriate authorization policy before adding business operations.

### Declarative modules

Use `boot::module<Derived, Services...>` for one or more services. List the default
factories after the derived type. The host can override each factory before
registration. `boot::inject` specifies constructor dependencies resolved as
shared pointers. Supply the dependency implementations in the composition root.

```cpp
struct catalog_module final
    : boot::module<catalog_module, boot::inject<product_service, product_repository>, status_service>
{
    static constexpr std::string_view module_name{"catalog"};
    using dependencies = boot::requires_modules<boot::tenant_module, boot::identity_module>;

    static void bind(boot::module_builder& module)
    {
        module.service<product_service>().crud();
        module.service<status_service>().get<&status_service::read>({
            .path = "/catalog/status",
            .summary = "Read catalog status",
            .permission = "catalog:status:read"
        });
    }
};
```

Use `.get<&status_service::read>(spec)` for a method known at compile time.
The handler retains the singleton and returns its task directly when no
tenant scope or scalar argument needs to survive suspension. For overloaded
tenant DTO commands use `.post<web::tenant_action(&Service::method)>(spec)`.
Runtime registration with `.get(spec, method)` remains available.

Use `module.scoped_service<T>(make_resolver)` for request-owned services.
The factory builder runs once against the live container. Each request gets
its own service handle, retained through coroutine completion. Offline
export skips construction. The Chat and Identity modules use this form.
A live factory must return a valid handle or an error. The typed request
factory replaces the former request_service wrapper.

Use `module.options<T>(section)` for immutable controller settings. Offline
export returns an empty pointer. Resolve runtime-backed services in component
factories with `resolver.get<cnetmod::application::application_runtime>()`.
Install middleware in `prepare`, which runs only during live composition.

Put controller bindings in `static void bind(boot::module_builder& module)`.
For example, Tenant calls `bind_api_key(module.service<api_key_service>())`.
Keep the route metadata in the controller when a module has several controllers.
Use `static configure_components(registration_context&)` for custom factories
that need configuration, such as the metered LLM provider. This hook returns
`std::expected<void, std::string>` and runs before the default factories.

Pass route metadata directly in `bind`. For each method, the path alone is
shorthand for `{.path = ...}`. The example generates `Get_catalog_status`
and the tag `catalog`, with RPC path `/cnetboot.v1.CatalogService/GetCatalogStatus`.
Changing `.summary` or `.permission` leaves these names unchanged. Set
`.operation_id`, `.tag` or `.rpc_operation` explicitly to pin public names.
Permissions are opt-in and are never inferred from the path.
Use `get` and `del` for bodyless calls and `post`, `put` and
`patch` for a single DTO. A service method can take a tenant scope followed by its DTO or a single
path argument. A method with one scalar parameter on GET or DELETE reads
one `:name` segment, or a required query field when there is no path
parameter. Integer arguments use the positive ID parser. A method can
also take a path argument before its POST body.

```cpp
module.service<product_service>()
    .post<&product_service::create>({.path = "/catalog/products", .summary = "Create a product",
           .permission = "catalog:product:create", .success_status = 201})
    .get<&product_service::read>({.path = "/catalog/products/:id", .summary = "Read a product",
          .operation_id = "ReadProduct", .permission = "catalog:product:read"});
```

For projections and request-specific metadata, pass a free function whose
first argument is a reference to the service. It can accept a request context
and the DTO. Keep transport details in that adapter. Reserve raw and streaming
router methods for transfers, server-sent events and external callbacks.
The host calls the same `bind` for live and offline routes. Keep live jobs,
middleware and recovery in the lifecycle hooks. For request-owned services,
use `web::service_api<T>::scoped(api, resolver)` and chain `crud<Policy>()`,
`page<Reply>(spec, filter, project)` or custom service methods. The resolver
runs per request and the handler retains its service through coroutine completion.

### Generate a CRUD extension

```sh
python script/new_module.py product --crud --out extensions/product
cmake -S backend -B backend/build-product -DCNETBOOT_SERVER_PROFILE=saas -DCNETBOOT_EXTENSIONS="$PWD/extensions/product" -DBUILD_TESTING=ON
cmake --build backend/build-product --target product_server
ctest --test-dir backend/build-product -R product_self_test --output-on-failure
```

The generated module uses the tenant and identity modules from the `saas` or
`full` profile. Its process-local store supports tenant-scoped CRUD, pagination
and an exact value filter. Records disappear when the process stops. Replace
the example store with a durable repository for production. Only `value` is
writable. Inspect the exported permissions and grant the appropriate actions
to the intended roles. Run `product_server export-artifacts --out artifacts`
to inspect OpenAPI, Protobuf and RBAC output without starting the database.


### Automatic resource services

Import `cnetboot.framework.web.resource_engine` for `web::service_api`. A service that implements
`web::resource_store` can expose all five operations with one declaration. Register the tenant
capsule store in the host. Define `using resource_spec = my_spec;` on the service for automatic
policy selection, or pass the policy explicitly. The policy supplies the entity, primary key,
tenant key, field allowlists, base path, tag and permission prefix.

```cpp
static void bind(boot::module_builder& module)
{
    module.service<FlagService>().crud().post<&FlagService::import_flags>({.path = "/flags/import", .operation_id = "ImportFlags",
                        .tag = "flags"});
}
```

For a specialized create operation, replace the binding above with a configured declaration.
Each call to `crud` mounts immediately. Do not mount the same resource twice.

```cpp
routes.crud<flag_spec>([](auto& resource) {
    resource.without(web::crud_op::create)
        .page_bounds({.max_size = 50, .max_page = 200, .max_offset = 10'000})
        .strict_pagination(true);
}).post<&FlagService::register_flag>({.path = "/flags", .operation_id = "RegisterFlag", .tag = "flags",
         .permission = "flags:create"});
```

For standalone registration use `web::service_api{api, store}.crud<Spec>();`.
Use a distinct `Spec::resource_name` when several resources share one service tag.
HTTP and gRPC share tenant resolution, permissions, field selection and pagination.
Protobuf mutations use optional fields so omitted values survive PATCH. Collection fields
use JSON text in a single Protobuf string to preserve empty arrays. To send explicit null,
use JSON or gRPC JSON. Binary page replies carry projected rows plus total, page and pageSize.

Custom actions derive their operation name from the path suffix independently of permission.
For overrides use `web::route_parameter(req, "id")` and `web::route_query(req)`. Create and
update overrides take a third argument of type `const cnetmod::json::document&` for
the decoded body. Use `framework::pagination::resource_query` in the store so it has no HTTP dependency.
Overrides own their business checks and output projection. Their dynamic document replies
use the standard JsonValue envelope on binary RPC. The tenant Webhook controller demonstrates
a typed create route alongside generated list, read, update and delete routes.


## Migrating existing integrations

* Regenerate the TypeScript client from the server profile in use. Replace saasList, saasRead, saasUpdate and saasDelete with webhookList, webhookRead, webhookUpdate and webhookDelete. The HTTP paths and published Protobuf methods are unchanged. The provider callback stays in OpenAPI and is omitted from the ordinary client. Keep sending the original provider payload and headers.
* Use a distinct resource_name for each resource sharing a tag. Custom action names now include member or collection before the action. For example, a demo_flag member action named approve generates DemoFlagMemberApprove. Update consumers of custom RPCs before deploying both sides. Duplicate operation IDs and ambiguous client method names fail generation.
* Pass native_extension{install, describe} through bootstrap_options.native. Use an explicit empty declaration for native extensions without public endpoints. Reserve host_finalizer for the host.
* Link the platform components used by a module directly, or use cnetboot::platform for an aggregate consumer. The unused platform_core and platform_infra targets have been removed. Use billing_mapper in monitoring and C++ code.
* Configure settlement persistence in one call. For row-based writers, supply the transaction backend through settlement_mapper.transaction and keep it alive for the engine lifetime. For atomic settlement, use commit_atomic without row writers or an outer transaction.
* Refresh the checked-in Protobuf baseline only from a full build with gRPC enabled. Other profiles can export their contracts to a separate directory.

## Redis cache and stream keys

Build against a cnetmod SDK with typed Redis Streams, lease operations and integer scripts. Rebuild the SDK before compiling the application when these module interfaces change.

When Redis is configured, inject `framework::cache::redis_cache` and bind the authorized tenant scope once per request. The cache adds the tenant and cache segments to each logical key. Values use JSON by default.

```cpp
auto cache = redis_cache->for_tenant(scope);
auto result = co_await cache.get_or_load<product_dto>("product:42", 60s, loader);
```

The asynchronous loader returns `std::expected<std::optional<product_dto>, std::error_code>` inside a task. Only a missing key invokes it. Empty results are left uncached. Redis, codec and write errors propagate to the caller. Use a positive TTL and call `invalidate` after a successful update. Concurrent misses can each invoke the loader.

The Redis Streams consumer uses XAUTOCLAIM and requires Redis 6.2 or newer. With the default empty SDK namespace the existing stream keys and consumer groups stay unchanged. Earlier queue adapters bypassed the SDK namespace. If a custom template sets a prefix, keep an unprefixed template for the existing queue or migrate its keys before enabling the prefix. Pause producers and consumers during migration, check for destination collisions, and verify group offsets and pending deliveries before resuming. Changing the queue topic prefix also changes the stream key.

Set `mq.stream_block_ms` to a value from 0 to 60000. The default of zero polls immediately. A positive value waits for new messages only when reclamation returned no work. Each waiting consumer holds one pooled connection. Leave capacity for producers and ordinary requests, or dedicate a pool to streaming. The SDK adds the requested wait to the exchange timeout. An expired server wait returns an empty batch.

The queue sends one XACK for the successfully handled IDs in each batch. A partial acknowledgement returns an error. A crash before XACK can cause redelivery of earlier successes, so make handlers idempotent and keep `claim_idle_ms` above the longest expected batch duration.

## Queue delivery and settlement

The platform resolves the configured queue at startup. The container owns it, and the tenant consumer requests batches from it. A handler returning an error or throwing does not count as an acknowledged message. In-memory and MQTT consumers restore failed deliveries to the front of their local inbox. The MQTT retry buffer does not survive a process restart. Redis Streams leaves failures pending for reclamation. AMQP consumers require broker confirmation of the local settlement operation.

Kafka retains a polled batch and stops at the first handler failure. This can delay other partitions in that batch. Successful commits remove the confirmed prefix. A topic change closes the existing consumer before joining the new subscription. An interrupted session resumes from broker offsets. Handlers should use outbox_id for idempotency because delivery may repeat after an uncertain commit.

For the broker integration test, set CNETBOOT_TEST_KAFKA_URL and optionally CNETBOOT_TEST_KAFKA_SECOND_TOPIC to exercise two ordered records and a subscription change. Use a separate run with CNETBOOT_TEST_KAFKA_FAIL_COMMIT=1 only with a fixture that rejects the first OffsetCommit. For AMQP 1.0 provision the queue named by the configured prefix and topic before starting the test.

Billing IDs are opaque. New invoices, subscriptions and refunds use the existing inv-, sub- and ref- prefixes with random suffixes. Existing stored IDs continue to be read unchanged. The planner computes candidate changes synchronously from a borrowed view. Only a confirmed, nonduplicate commit updates the local cache and triggers quota callbacks. Callbacks run outside the cache lock.

## Job ownership

Register jobs during composition. The final host module starts the driver after all startup hooks succeed. Use local_only for maintenance of process-local state. Distributed jobs should use guarded_handler and check job_context.cancelled() after each asynchronous call and before committing changes. The owner string is a lease identity valid during the callback. It is not a monotonically increasing database version. Use transactional version checks or idempotency keys for irreversible work. Cancellation cannot undo an external request already accepted by a remote system.

Watch cnetboot_job_stalled and cnetboot_job_lease_losses_total alongside failures and lock contention. The scheduler cancels guarded work when renewal fails. Existing parameterless callbacks retain their original behavior. The host cancels managed loops on shutdown.

## Module catalog and diagnostics

The built-in catalog is in backend/cmake/ModuleCatalog.cmake. Each entry specifies its C++ bootstrap name, profiles, direct dependencies, configuration sections and owned migration versions. CMake generates the server imports, link list and catalog. A static assertion checks that the C++ dependency type list agrees with the catalog. The architecture gate still reviews the allowed business domains. Keep applied SQL files immutable. New module-specific SQL and XML files belong in the module's migrations and mapper directories. Duplicate migration versions are rejected during configuration.

Use the modules command to print startup order and direct dependencies, including the platform root. The same data is included as modules.json in export-artifacts. This describes the application module catalog. Native registration callbacks are opaque to the catalog. The CLI rejects missing or cyclic declared dependencies before composition.

For an extension generated with BUILD_TESTING enabled, run its isolated test without starting MySQL or Redis.

```sh
ctest --test-dir backend/build-clang -R '^sample_extension_self_test$' --output-on-failure
```

The module_test_context fixture builds a real component container, accepts a component_collection of overrides and binds the module to an in-process HTTP router. Use client() for requests, schema() for OpenAPI operations and proto() for the protobuf schema. Supply middleware explicitly for tests that exercise a particular chain. This fixture does not start production authentication, migrations or background services. See backend/testing/module_services.cpp for five HTTP methods and their gRPC calls.

## Conditional infrastructure

Set bootstrap_options.configure_starters to register replacements before the platform adapters. The callback receives registration_context, including typed options. A starter factory runs through the native resolver. An explicit replacement takes priority over a default factory. The when_present helper checks previously registered component types in the current collection. Named registrations must use the same name as the consumer.

```cpp
options.configure_starters = [](cnetmod::application::registration_context& ctx)
    -> std::expected<void, std::string> {
    cnetboot::bootstrap::starters defaults{ctx.components};
    defaults.provide<clock_service>([](auto&) {
        return std::make_shared<clock_service>();
    });
    defaults.when_present<report_service, clock_service>([](auto& resolver) {
        return std::make_shared<report_service>(resolver.template shared<clock_service>());
    });
    return {};
};
```

## SQL diagnostics

Start the server with CNETBOOT_WATCH_CONFIG=1. In the watched YAML file, set platform.sql_debug_log to true and platform.slow_query_threshold_ms to a positive integer (default 200). Save the file atomically. Set the switch back to false to stop capture. CNETBOOT_SQL_DEBUG=1 overrides the file and forces capture for the process lifetime. The log-level-only watcher does not reload SQL settings.

The process console prints managed ORM statements after policy rewriting, duration in microseconds and parameter count. Normal queries use info and slow queries use warn. Automatic logging retains placeholders and truncates SQL text at 4096 bytes. Always bind values because literals in raw SQL text can appear in the log. For a local reproduction with trusted data, format_executable_sql renders a statement explicitly. Calls that bypass the ORM, including direct driver calls, do not use this observer.

The cnetboot_sql_debug_threshold_ms metric is zero when disabled. If a file change also modifies a restart-only setting, cnetboot_config_restart_required stays set even though the SQL controls apply immediately.

## Configuration reload

Enable CNETBOOT_WATCH_CONFIG=1 to watch the configuration file. Replace the file atomically. The host validates updated sections before publishing runtime-safe options. The diagnostics section accepts positive slow_job_ms and outbox_overdue_ms values. An invalid threshold keeps the last valid snapshot. Listener port changes require a restart. To restore an earlier configuration, replace the file with the previous valid revision. The watcher keeps startup section values in memory to compare restart-only changes and writes no backup files. A pending restart survives unrelated runtime changes and clears when the original settings are restored. CNETBOOT_WATCH_LOG_LEVEL=1 remains available for log-only changes if the full watcher is disabled.

Monitor cnetboot_config_applied_total, cnetboot_config_rejected_total and cnetboot_config_restart_required. The two threshold gauges feed the Prometheus alerts for slow jobs and overdue outbox deliveries. Configuration values used to construct services remain fixed until restart unless the owner explicitly uses a runtime-safe monitor.
