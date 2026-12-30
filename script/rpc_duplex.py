"""Optional loopback-only streaming adapter for the generated duplex services.

Run beside the generated Python stubs. Each received message invokes exactly
one native typed operation. A response is sent before reading the next input.
There is no automatic retry or transaction spanning multiple messages.
"""
import argparse
import asyncio
import grpc
from grpc_reflection.v1alpha import reflection
import cnetboot_pb2
import duplex_pb2

FORWARD = {"authorization", "x-api-key", "x-tenant-id", "traceparent", "tracestate",
           "x-workspace-id", "x-request-id", "accept-language"}


def bridge(invoke):
    async def stream(requests, context):
        metadata = [(k, v) for k, v in context.invocation_metadata() if k in FORWARD]
        async for request in requests:
            if context.cancelled():
                return
            remaining = context.time_remaining()
            try:
                result = await invoke(request, metadata=metadata,
                                      timeout=min(remaining, 30) if remaining is not None else 30)
            except grpc.aio.AioRpcError as exc:
                await context.abort(exc.code(), exc.details() or "")
            yield result
    return stream


async def start(upstream, port, reflect=False):
    options = (("grpc.max_receive_message_length", 4 << 20),
               ("grpc.max_send_message_length", 4 << 20), ("grpc.enable_retries", 0))
    channel = grpc.aio.insecure_channel(f"127.0.0.1:{upstream}", options=options)
    server = grpc.aio.server(options=options, maximum_concurrent_rpcs=128)
    services = []
    for service in cnetboot_pb2.DESCRIPTOR.services_by_name.values():
        duplex = duplex_pb2.DESCRIPTOR.services_by_name[service.name + "Duplex"]
        handlers = {}
        for method in service.methods:
            invoke = channel.unary_unary(f"/{service.full_name}/{method.name}")
            handlers[method.name] = grpc.stream_stream_rpc_method_handler(bridge(invoke))
        server.add_generic_rpc_handlers((grpc.method_handlers_generic_handler(duplex.full_name, handlers),))
        services.append(duplex.full_name)
    if reflect:
        reflection.enable_server_reflection(services + [reflection.SERVICE_NAME], server)
    actual = server.add_insecure_port(f"127.0.0.1:{port}")
    if not actual:
        raise RuntimeError("Cannot bind loopback gRPC adapter")
    await server.start()
    return server, channel, actual


async def serve():
    parser = argparse.ArgumentParser()
    parser.add_argument("--upstream", type=int, default=8080)
    parser.add_argument("--port", type=int, default=8081)
    parser.add_argument("--reflection", action="store_true")
    opts = parser.parse_args()
    server, channel, _ = await start(opts.upstream, opts.port, opts.reflection)
    try:
        await server.wait_for_termination()
    finally:
        await server.stop(3)
        await channel.close()


if __name__ == "__main__":
    asyncio.run(serve())
