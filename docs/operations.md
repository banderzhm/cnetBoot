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

Use a configured backend build with the cnetmod SDK. Enable external projects with CNETBOOT_EXTENSIONS and launch the generated server from its binary directory.

```sh
cmake -S backend -B backend/build-clang -DCNETBOOT_SERVER_PROFILE=kernel -DCNETBOOT_EXTENSIONS="$PWD/extensions/sample_extension"
cmake --build backend/build-clang --target sample_extension_server
cd backend/build-clang/extensions/sample_extension
./sample_extension_server doctor
./sample_extension_server serve
```

The helper generates a kernel application.yaml plus mapper and migrations directories. Supply the database password and JWT secret through the environment as for the main server. The sample anonymous echo endpoint is for smoke tests. Apply the appropriate authorization policy before adding business operations.

The service_module base resolves the service and its constructor dependencies from the host. Register the dependency implementations in the composition root. The bind method declares POST operations once. Offline export reads the same method signatures without constructing the business service. The CLI host checks the live OpenAPI and Protobuf contracts against the offline declarations before serving requests. Legacy native modules contributing public operations must provide declare_native_offline_contract. The static module catalog validates dependencies and sorts them before registration. The native host stops initialized modules in reverse order.

## Job ownership

Register jobs during composition. The final host module starts the driver after all startup hooks succeed. Use local_only for maintenance of process-local state. Distributed jobs should use guarded_handler and check job_context.cancelled() after each asynchronous call and before committing changes. The owner string is a lease identity valid during the callback. It is not a monotonically increasing database version. Use transactional version checks or idempotency keys for irreversible work. Cancellation cannot undo an external request already accepted by a remote system.

Watch cnetboot_job_stalled and cnetboot_job_lease_losses_total alongside failures and lock contention. The scheduler cancels guarded work when renewal fails. Existing parameterless callbacks retain their original behavior. The host cancels managed loops on shutdown.
