# Shared HTTP and unary gRPC endpoints

A typed route registers one handler for HTTP JSON, binary HTTP and unary gRPC.
The adapters share validation, authentication, permissions and response DTOs.
The existing authentication methods keep their original names and tags.

| Existing POST path | Method in cnetboot.v1.AuthService | Request | Reply |
| --- | --- | --- | --- |
| /api/auth/register | Register | EmailRequest | EmailReply |
| /api/auth/login | Login | LoginRequest | TokenReply |
| /api/auth/claim-guest | ClaimGuest | EmailRequest | EmailReply |
| /api/auth/refresh | Refresh | RefreshRequest | TokenReply |
| /api/auth/logout | Logout | Empty | LogoutReply |

## Build and discovery

Use the repository's dependency build script to enable HTTP and gRPC in
cnetmod. CMake enables the adapter when the SDK exposes cnetmod::grpc.
Pass -DCNETBOOT_ENABLE_GRPC=OFF to keep the JSON-only API.
Run the following command to generate the contract from the actual routes.

    cnetboot_server export-artifacts --out generated

The output includes cnetboot.proto, openapi.json, client.ts and rbac_seed.sql.
An SDK without gRPC or a disabled adapter produces a proto file without
services. Inspect x-grpc-path in OpenAPI to discover standard gRPC paths.

## Call a shared endpoint

* Existing JSON callers keep their URLs. The default request type is JSON.
* For binary HTTP send Content-Type: application/x-protobuf and a serialized
  request without a gRPC envelope. Accept selects application/json or
  application/x-protobuf. A missing or wildcard Accept mirrors the input.
  HTTP errors retain JSON or problem+json and the original HTTP status.
* Native clients use the generated proto over HTTP/2, for example
  /cnetboot.v1.AuthService/Login. The existing POST path also accepts
  gRPC frames. An alias requires a gRPC media type.
* application/grpc and application/grpc+proto carry binary protobuf.
  application/grpc+json uses the same JSON keys as the HTTP API inside a
  gRPC envelope. Use a compatible custom client codec. Only identity request
  compression is enabled. This adapter does not implement gRPC-Web.
* Pass authorization: Bearer <token> in metadata for protected methods.
  Refresh also accepts a refresh_token in the message. HTTP JSON uses
  refreshToken. Keep tokens and passwords out of logs.
* Each authentication payload is limited to 4096 bytes. Repeat protection
  uses the canonical DTO, operation, resource and actor. Anonymous requests
  remain separated by IP and user agent. Use an explicit Idempotency-Key
  for operations that need replay. Typed replay runs after authorization,
  stores the binary reply and renders it for the requesting protocol.
  A different body under the same key returns a conflict. Billing's
  application-level keys remain independent of this middleware.

## Add a typed operation

Define the request and response as public aggregates in the module's DTO
directory. A handler can take only a DTO. Here the service returns a
task containing a typed result.

    api.post_json<create_order_request>(
        {.path = "/api/orders", .operation_id = "createOrder", .tag = "orders",
         .permission = "order:create"},
        [service](const create_order_request& body) {
            return service->create(body);
        });

This emits /cnetboot.v1.OrdersService/CreateOrder. No field table, generated
C++ class, RPC handler or separate registration is required. The operation
name defaults to the verb and path when operation_id is empty. Prefer a
stable operation_id if the HTTP path can change. A tag prefix is removed
from camel-case operation IDs such as authLogin.

The same policy applies to get_json, patch_json, del_json and tenant-scoped
get, post and del. Existing context-taking handlers remain supported.
Path segments and declared query parameters become fields on the
generated request. For example, GetUserAuthorization accepts
GetUserAuthorizationRequest(id="42"). Path IDs use strings to retain the
HTTP parser's validation and support opaque identifiers. Integer query
parameters use optional int64. Existing request body fields keep their tags.

Handlers can read route_parameter(req, "id") and route_query(req).
Original HTTP routes always use the URL. Existing binaries can keep sending
x-cnetboot-path-id and x-cnetboot-query on gRPC aliases. Conflicting path IDs
and mixed query sources are rejected. Regenerate client sources when
upgrading from Empty to the new typed request. Existing compiled clients
can still send the old payload and metadata.

Use raw routes for custom byte streams, signed callbacks or SSE. The
resource engine keeps its own field restrictions. Only public projections
belong in replies. A CNETMOD_JSON field list also restricts the protobuf
projection. An aggregate without a mapping can supply a static
protobuf_name(std::string_view) function to return a historical member
name, or an empty name to exclude that member from reflection. Never put
sensitive data in a public DTO solely on the strength of naming conventions.

## Field assignment and compatibility

Boost.PFR reads the C++ member names and types. Field names follow the C++
members. JSON keeps its existing codec. Supported fields include strings,
booleans, signed and unsigned integers through 64 bits, float, double,
nested aggregates, recursive trees, optional values and vectors. Optional
vectors use a wrapper to preserve omitted versus explicitly empty lists.
Root vectors use an items wrapper. Dynamic JSON uses JSON text. The codec
limits message nesting to 64 levels.

| C++ member | Protobuf representation |
| --- | --- |
| enum or enum class | Integer with the underlying width and sign |
| map or unordered_map | Sorted repeated key/value entries |
| variant | Message containing oneof selection, ordered by alternative |
| wire::bytes | bytes, hexadecimal in JSON |
| wire::uuid | 16 bytes, hexadecimal in JSON |
| UUID with is_nil, from_string and to_string | Canonical text |
| wire::decimal | Validated decimal text with no floating point conversion |
| system_clock time point | Signed 64-bit ticks since the epoch |

Keep timestamp units and variant order stable. Use sys_time<milliseconds>
for new cross-language contracts. Changing a unit or the meaning of an
integer needs a versioned migration even when the wire type is unchanged.

The build embeds framework/web/published.proto. Existing tags are pinned,
including the original large tags. New fields receive the smallest unused
legal numbers in lexical order. Allocation skips reserved tags and
19000 through 19999. Unpublished fields can change numbers until their
snapshot is recorded. Changing a pinned type or reintroducing a retired
name fails contract generation.

To record the generated schema at release time, run this target and commit
the updated snapshot with the API change. Ordinary builds leave sources alone.

    cmake --build build --target cnetboot_update_proto

The exporter reserves removed field numbers in retained messages. The
snapshot records the retired name in the comment on each reserved line.
Keep the machine-generated file intact. Contract history only covers
snapshotted fields and retained message types. Use a new service version
for incompatible changes.

## Clients and service governance

Install grpcio, grpcio-tools, grpcio-reflection and h2 in a Python
environment. For Go, put protoc-gen-go and protoc-gen-go-grpc on PATH.
The SDK generator reads both exported files in the same directory.

    python script/rpc_sdk.py generated/cnetboot.proto --baseline backend/framework/web/published.proto --locked --out sdk --go
    cd sdk/go && go mod tidy && go test ./...

The generator produces typed Python and Go clients, a FileDescriptorSet
and the optional streaming schema. The TypeScript client comes from the
server export. Set PYTHONPATH to sdk/python for the following example.

    from rpc_proxy import Client
    with Client("http://127.0.0.1:8080", transport="grpc") as client:
        catalog = client.service("AiService").ListLlmProviders()

Switch transport to "http" to keep the typed method while sending binary
HTTP to the original URL. Pass metadata as lowercase key/value pairs.
Use HTTPS for remote connections. Keep credentials scoped to trusted
destinations. The Go test accepts CNETBOOT_LOOPBACK=1 for live verification.

Import cnetboot.framework.web.rpc_client for native calls. Own a client per
service and event loop. The client leases a connection per concurrent call,
keeps up to eight idle connections per destination, caps active calls at 32,
and uses cnetmod weighted balancing, retry budget and per-host breakers.
Use replace() to publish a new discovery snapshot from your resolver.

    namespace rpc = cnetboot::framework::web::rpc;
    rpc::client ai{io, "cnetboot.v1.AiService", {{"local", "http://127.0.0.1:8080"}}};
    auto result = co_await ai.invoke<cnetboot::ai::dto::llm_catalog_response>(
        "ListLlmProviders", cnetboot::framework::web::wire::empty_request{},
        {.idempotent = true});

Retries default to off. Native DTO calls require the DTO matching the
published tags. Use generated stubs for synthesized URL request types.
A handler may accept (const Request&, const wire::call&). This context
provides a steady-clock deadline, the request cancellation token and the
incoming traceparent. Pass it as options.parent to propagate deadlines,
cancellation and child spans. Standalone calls use a local I/O timer.
Calls with a parent use its cancellation token and send the remaining
timeout upstream. Do not retain the borrowed token after request completion.
Business code must cooperate with cancellation. Cancellation cannot undo
completed writes.

## Runtime inspection and streaming

The native server exposes grpc.health.v1.Health/Check for liveness and
drain state. Use /health/ready for dependency readiness. Set
CNETBOOT_GRPC_REFLECTION=1 to opt into public v1 and v1alpha service
listing and file lookup. Restrict discovery to trusted networks. The
native reflection adapter consumes a finite batch per HTTP/2 request.
Method-level completion, failure, latency sum/count and in-flight metrics
are published on /metrics. Metric labels use registered service and method
names only.

## Native gRPC streams

Build with the cnetmod SDK exporting CNETMOD_GRPC_NATIVE_STREAMS.
Connect the generated duplex.proto stubs to the same HTTP/2 endpoint as
the unary stubs. No proxy process is required. For example, on an open
grpc.aio channel, send and receive a message before closing the request.

```python
call = duplex_pb2_grpc.AiServiceDuplexStub(channel).ListLlmProviders(timeout=5)
await call.write(cnetboot_pb2.Empty())
catalog = await call.read()
await call.done_writing()
```

Every generated unary alias has a corresponding Duplex method. Each message
runs the original route with a fresh request scope, including authorization,
validation and idempotency checks. Messages are sequential and share the
stream metadata and deadline. A failure ends the stream with gRPC trailers.
Earlier writes are not rolled back. Use separate calls for different
idempotency keys. Raw uploads and chat SSE retain their original transports.
The request stream still has an aggregate HTTP body limit and individual
messages have route limits. Reflection lists both schemas when enabled.

The default build requires cnetmod 97355212 with native gRPC enabled.
Reinstall the SDK after updating the submodule. Use CNETBOOT_ENABLE_GRPC=OFF
to deliberately build HTTP-only. An incompatible SDK fails configuration.
The Python adapter remains an optional compatibility tool for old deployments.

The final application module resolves each stream target once after all
business middleware is registered. It reuses the typed handler and business
middleware for each message with the original deadline and fresh scope.
It passes decoded Protobuf bytes without building an internal Unary frame.
The HTTP host sees one transport stream. Per-message metrics are separate
from Unary measurements. A cancelled stream cannot undo work already
committed by a handler. Long operations should inspect wire::call::cancelled().
The default platform request limit is 1 MiB across the stream. The decoder
also checks individual route limits. Stream metrics under cnetboot_rpc_stream_
include active streams, messages, failures, cancellations and time to first reply.

For a service returning a typed task, use
`api.post({.path = "/sample"}, service, &Service::handle)`.
The member accepts a DTO by value or const reference. Both the DTO member
validator and the ADL form are supported. Authentication still follows
the route policy. The framework derives the input and reply types.
Use rpc::client::duplex<Reply, Request>(method, next, accept, options)
with a producer returning task<optional<Request>> and a consumer returning
task<void>. The client processes one reply before asking for another request
and never retries after admission. See backend/testing/framework_rpc_client.cpp.

## Startup and service policies

The full host runs zero-row queries against ORM mappings after migrations.
They verify table and column availability, not type or index equivalence.
V012 creates login history and its lookup indexes. Deploy migrations with
the server. Invalid CNETBOOT_PROFILE values fail startup. Set
CNETBOOT_WATCH_LOG_LEVEL=1 to watch logging.level in the YAML file.
Other settings retain their normal application lifecycle.

default_service<Service, Dependencies...> installs a constructor factory
unless a binding already exists. The cnetmod resolver checks missing
dependencies and cycles. The architecture gate rejects direct runtime
references from business modules.

transaction::transactional<T>(factory, operation) creates a backend for
each outer operation. Use the pinned backend from the provided context.
Pass the context pointer to nested operations to join the transaction.
A nested error marks the parent rollback-only. Register cache invalidations
with scope.after_commit. tiered_cache<T>::cached(ttl, loader) returns a
tenant-scoped loader. Keep the cache and callable alive until calls complete.
Include authorization dimensions in keys and avoid caching private results
under shared keys. Tests in framework_outbox_scheduler_platform.cpp and
framework_saas_commercial_suite.cpp demonstrate rollback and invalidation.

For direct tests enable CNETBOOT_GRPC_REFLECTION=1 on the server,
set PYTHONPATH to the generated Python SDK and run backend/testing/duplex_interop.py.
Set CNETBOOT_TEST_NATIVE_STREAMS=1 for the authenticated test in wire_interop.py.

## Integration test

### Deadline, cache and transaction guarantees

The native server deadline fix is in the companion cnetmod patch based on
97355212. Rebuild and install the patched SDK before building this checkout.
For client calls each attempt has its own cancellation token. A local
deadline does not cancel the parent. The native test uses an open HTTP/2
upload with no client reset, so the server must wake its own suspended read.
Timeouts are cooperative for application callbacks and cannot preempt
arbitrary user code.

Cache followers on an I/O loop are posted back to that loop. A caller with
no current loop waits synchronously for the owner to finish. Do not block
a custom scheduler with synchronous cache calls. Recursive loads of the
same key from the same synchronous thread are rejected.

Pass a transaction_report pointer to unit_of_work::execute to distinguish
an abort from an unknown commit outcome and to collect post-commit failures.
A lost COMMIT reply requires reconciliation with the durable record before
another attempt. Billing reports SYSTEM.COMMIT_UNKNOWN with retryable=false.
After successful commit, hooks run independently and cannot roll back data.
Use a transactional outbox for side effects that must survive a process exit.

Every change to a migration file is copied by the incremental build. Never
rewrite a migration that has already run in a deployed environment. Create
a new numbered migration instead. A retired Protobuf field reserves both
its number and its name in generated contracts.

Run backend/testing/wire_interop.py against an isolated disposable database.
The test creates six accounts. It expects an active consumer role with
owner-only data scope, listening on loopback port 8080, and an isolated
test login rate limit with burst at least 24. Do not change production limits.
Use grpcio, grpcio-tools and h2 in the test Python environment.

    python backend/testing/wire_interop.py generated/cnetboot.proto

The test compiles the exported schema in a temporary directory. It exercises
the HTTP and native gRPC paths, a framed JSON client, malformed input,
authentication errors, alias duplicate detection and session renewal.
