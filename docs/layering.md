# Layering rules

Every bounded context uses sibling layers:

```text
modules/<context>/
  controller/  HTTP routing and protocol adaptation
  dto/         request/response transport types and projection
  service/     named use cases and business orchestration
  domain/      entities, value objects, rules and ORM records
  mapper/      data access contracts, implementations and XML statements
```

Controllers call services. Services coordinate domain rules and persistence. Mappers depend on
domain types. DTOs can project domain data without importing services, mappers, or controllers.
Bootstrap composes dependencies. A mapper must never resolve its own dependencies from Application.

### Data access and synchronization

Put data access interfaces in `mapper/<business>_mapper.cppm`. Bootstrap injects an implementation
or test double. A contract must not import a driver or a concrete mapper. For example,
`chat_service` maps `dto::chat_session_query` to `chat_session_filter` and calls
`chat_mapper`. Only `mysql_chat_mapper` builds ORM queries. Keep DTOs out of mapper and domain.
Domain files must contain synchronous values and rules. Put coroutine callbacks in services
or mapper contracts.

Match the public type, module suffix and filename. For example, `user_mapper` lives in
`mapper/user_mapper.cppm` and `mysql_user_mapper` implements it. Put shared SQL
parameter builders, statement registries and mapper error helpers under `mapper/detail/`.
Keep XML names in PascalCase, such as `UserMapper.xml`.

Business code may only use coroutine locks (`cnetmod::async_mutex` or
`cnetmod::async_shared_mutex`) or a Channel (`cnetmod::channel<T>`) for locking and waiting.
Release state guards before callbacks or network I/O. The gate rejects blocking mutexes, lock guards and
condition variables across repository-owned C++ sources, tests, examples and headers.
No file has an exemption. Read-mostly synchronous registries
publish immutable versions. Keep retryable edits free of side effects and dispatch callbacks
after the update completes.
Asynchronous code uses the caller's event loop. The architecture gate warns on
`sync_wait` in backend production code and reports the file and line without failing
the build. Prefer `co_await`. Before using `sync_wait`, check whether a third-party
framework requires a synchronous return and offers no asynchronous alternative.
Keep any necessary blocking bridge off event-loop threads. A cache miss waits on the in-flight channel. Waiting for active
requests to drain requires a running event loop. In asynchronous HTTP tests use
co_await client.request_async(method, target). Only the synchronous test entry
point owns a test loop.

Run `cmake --build <build-dir> --target cnetboot_architecture_gate` from the repository root.

The billing service directory has two implementation groups. The public
`billing_service` and the `payment_rail` contract stay at its root.
`providers/` implements `payment_rails` for individual gateways. `settlement/`
implements `settlement_engine` across checkout, refunds, reconciliation,
commit and cache management. The grouping does not change C++ import names.
Settlement uses the payment rail and settlement mapper contracts.

- Keep payment facts, settlement plans and transaction inputs in the billing domain. Each write
  transaction has one mapper implementation unit. Provider adapters verify and parse callbacks.
- Inject tenant file and webhook services at startup. Controllers must not construct fallback
  stores or import storage drivers. OIDC state belongs to the service instance.
- Parse paging with the shared web query helpers. Project audit records and permission trees
  in the system DTO package, preserving sibling order.
- File routes declare permissions and paths. Use web.file_transfer for HTTP uploads, HEAD and
  downloads. Keep storage operations and policy in file_service. Successful single uploads and
  multipart completion share finish_upload. Part retries do not count as completed files.
- Map chat DTOs to domain commands before opening an SSE response. Use web.stream_sse for
  transport, including terminal events and early disconnects.

## Storage adapters

Keep Redis and MySQL driver types in business mappers. For example, the system login guard
owns the account and client thresholds. It calls the login attempt mapper contract. The Redis
mapper owns key encoding and applies the rolling window and lock together per subject.
Bootstrap binds this implementation to the platform session template shared with JWT.
Infrastructure cannot import a business context. Cross-context dependencies use contracts
or services and never reach into another context's controller or mapper.

The user and chat route resolvers bind repositories to the current request in bootstrap.
The chat service owns the injected chat mapper for the lifetime of the request, including SSE
delivery. Its constructor receives the complete configuration. Controllers receive the
service directly and do not manage mapper lifetimes.

## Runtime boundaries

- Bootstrap supplies API key and invite writers, a webhook repository and a read-only
  tenant snapshot source. The services depend on these contracts, and the in-memory profile
  can omit persistence. A failed write must never publish an uncommitted change.
- User CRUD uses a request-bound user_mapper. Permission checks read roles, menus and
  department visibility through dedicated query interfaces. Only the mappers build XML
  parameters or access the statement registry. Services may import only their own mapper contracts.
- The resource_engine module exports service_api and the resource builder. resource_routes
  derives route metadata. resource_crud mounts the standard handlers after the builder registers
  custom actions. Wire schema generation, protobuf encoding and HTTP negotiation
  share one wire interface. JWT middleware delegates session persistence to jwt_session_store.
  Publish to live stores only after successful persistence. Tenant lifecycle owns archive exports.
- Register binary uploads with stream_put. The HTTP route enforces a 10 MiB request limit.
  Local storage stages chunks beside the destination and renames only after successful close.
  Signed PUT backends, form parsing and individual multipart parts use bounded buffering.
  A failed download after headers cancels the body reader.
- Chat adapters construct validated_message with make() before starting a turn. The domain checks
  content and context lengths once. The turn service accepts only validated messages.
- Keep HTTP metadata and schema registration in route_contract, hierarchy rules in resource_access
  and CRUD registration in resource_engine. Business services must not import HTTP modules.
- Audit filters use signed 64-bit IDs. Invalid or duplicate query fields fail binding. Path IDs
  must be positive and representable in the receiving service's type.

## Example

```text
system/
  controller/   auth_controller.cpp      user_controller.cpp
  service/      auth_service.cpp         permission_service.cpp    user_service.cpp
  mapper/       user_mapper.cpp          UserMapper.xml
  domain/       sys_user.cppm            sys_user_role.cppm         user_projection.cppm
  dto/          auth_dto.cppm            user_dto.cppm             role_dto.cppm
```

The interface filename determines the import. For example, import
`cnetboot.system.service.user_service` for `system/service/user_service.cppm`.
A controller and its implementation share the same C++ module. Register
controller units in the web target and the other layers in the core target.

The auth controller owns the existing login, registration, refresh, logout
and permission routes. The auth service manages sessions. The permission
service computes grants and data visibility. Bootstrap wires both into the
same controller for live requests and uses the same declarations for exports.

Use `service_api` with `.crud()` for field-restricted resources. For request-scoped
commands with audit actors, use `service_api<T>::scoped(api, resolver).crud<Policy>()`.
Use `.page<Reply>()` for read-only lists.
Keep binary framing and SSE in controllers. File operations and webhook
subscription creation belong in their respective services.

## Naming

Service names describe a concrete capability: `authorization_service`, `chat_service`,
`login_guard`. Mechanical grouping names such as `batch_service`, `common_service`, `base_service`
or `manager_service` are rejected because they hide ownership and grow into unrelated collections.

## AI boundary

Provider/model types stay in `modules/ai/service`. The rest of the application uses the
provider-neutral `llm_service`, `llm_request`, and `llm_response` contracts. Provider registration,
multi-key strategy and fallback are explicit composition decisions.

## Automated enforcement

`testing/framework_layering_boundaries.cpp` scans the production tree and fails when:

- an unexpected built-in business module appears;
- vertical-domain terminology leaks into the base template;
- a DTO is placed inside a controller directory;
- an ORM record is placed inside a mapper directory;
- a service uses a forbidden generic name;
- required system/chat DTO or AI provider boundaries disappear.

Run it through CTest after every architecture change.

## SQL ownership

Use typed repositories for CRUD. Keep explicit SQL in mapper XML and schema
changes in migration files. Controllers and services call domain operations.
The architecture gate rejects inline SQL literals in production C++.

Use `cnetboot_embed_mapper` for statements that must run before the runtime
registry loads or on a caller-owned MySQL connection. The checkout, settlement,
refund, outbox, permission, migration and tenant adapters use this path.
Edit the XML source and rebuild. Deployment excludes these embedded copies.
The adapter binds named values, reports missing arguments, checks projection
aliases and calls the SQL debug hook without logging bound values.
Migration scripts and generated model probes still run as external inputs.

## Module binding

Built-in business modules and generated extensions share `module<Derived, Services...>`.
Declare routes once in `static void bind(module_builder&)`. Use `service<T>()`
for singletons and `scoped_service<T>(make)` for request-owned services.
The base class provides the live and offline entry points. The static catalog handles
dependency order separately. Keep infrastructure startup in `prepare` and
recovery in `on_started`. Neither runs during offline export.

Controllers delegate availability checks to the web layer. A request service
can return a unique or shared handle. Its offline representation has no
factory and reports an unavailable service if invoked. The architecture gate
rejects separate offline hooks in business bootstrap interfaces and explicit
contract-mode branches in controllers. Use `service_api` for ordinary
unary actions. Bind a service member for a direct operation and use a typed
controller function for DTO projection or HTTP-specific metadata. Service
methods do not import the HTTP request type. The export check requires a
summary, operation ID and tag for each built-in endpoint.

## Dispatch costs

The host uses virtual lifecycle methods for startup and shutdown. A bound
unary endpoint retains its handler directly. Prefer a method template argument
when registering known actions. Keep an owning reference in the route and
borrow the singleton for each request. Hold scoped service handles, tenant
scopes and decoded keys across suspension until the service task completes.

Run `cnetboot_module_services_test --bench-bind` in Release for an in-process
HTTP and gRPC status-handler benchmark. It checks each response, uses a fresh
request and response per call, and excludes route matching and transport I/O.
Compare repeated, alternating runs pinned to the same core.
