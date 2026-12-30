"""Exercise an open bidirectional stream against a live cnetBoot instance."""
import asyncio
import socket
import grpc
import cnetboot_pb2 as pb
import duplex_pb2_grpc as api
from time import monotonic
from grpc_reflection.v1alpha import reflection_pb2 as reflect, reflection_pb2_grpc
from rpc_proxy import Client


def early_rejection():
    """Verify late DATA on a rejected upload cannot terminate another stream."""
    from h2.connection import H2Connection
    from h2.events import ConnectionTerminated, DataReceived, TrailersReceived, ResponseReceived

    conn = H2Connection()
    conn.initiate_connection()
    with socket.create_connection(("127.0.0.1", 8080), timeout=4) as peer:
        def start(stream, method):
            conn.send_headers(stream, [(":method", "POST"), (":scheme", "http"),
                (":authority", "127.0.0.1:8080"), (":path", "/cnetboot.duplex.v1." + method),
                ("content-type", "application/grpc"), ("te", "trailers")])

        def receive(stream, rejected=False):
            peer.sendall(conn.data_to_send())
            while True:
                data = peer.recv(65535)
                assert data
                for event in conn.receive_data(data):
                    assert not isinstance(event, ConnectionTerminated)
                    if getattr(event, "stream_id", None) != stream:
                        continue
                    if isinstance(event, DataReceived) and not rejected and event.data:
                        return
                    if rejected and isinstance(event, (ResponseReceived, TrailersReceived)):
                        status = dict(event.headers).get(b"grpc-status")
                        if status is not None:
                            assert status == b"16", status
                            return

        start(1, "AiServiceDuplex/ListLlmProviders")
        conn.send_data(1, bytes(5))
        receive(1)
        start(3, "ChatServiceDuplex/CreateChatSession")
        peer.sendall(conn.data_to_send())
        conn.send_data(3, bytes(5))
        pending = conn.data_to_send()
        receive(3, rejected=True)
        peer.sendall(pending)
        conn.send_data(1, bytes(5), end_stream=True)
        receive(1)
        print("PASS rejected upload with late DATA and active sibling")


async def run():
    async with grpc.aio.insecure_channel("127.0.0.1:8080") as channel:
        stream = api.AiServiceDuplexStub(channel).ListLlmProviders(timeout=5)
        started = monotonic()
        for index in range(3):
            await stream.write(pb.Empty())
            assert isinstance(await stream.read(), pb.LlmCatalogResponse)
            if index == 0:
                print(f"PASS native first reply before half-close in {1000*(monotonic()-started):.2f} ms")
        denied = api.ChatServiceDuplexStub(channel).CreateChatSession(timeout=4)
        # Authorization can finish before the first write. Exercise in-flight
        # DATA separately with a deterministic HTTP/2 frame sequence.
        assert await denied.code() == grpc.StatusCode.UNAUTHENTICATED
        cancel = api.AiServiceDuplexStub(channel).ListLlmProviders(timeout=5)
        await cancel.write(pb.Empty())
        cancel.cancel()
        assert await cancel.code() == grpc.StatusCode.CANCELLED
        expired = api.AiServiceDuplexStub(channel).ListLlmProviders(timeout=0.25)
        await expired.write(pb.Empty())
        assert isinstance(await expired.read(), pb.LlmCatalogResponse)
        assert await expired.code() == grpc.StatusCode.DEADLINE_EXCEEDED
        print("PASS duplex replies before half-close, authorization, deadline and cancellation")
        raw = channel.stream_stream("/cnetboot.duplex.v1.AiServiceDuplex/ListLlmProviders")(timeout=5)
        await raw.write(b"")
        assert await raw.read() is not grpc.aio.EOF
        await raw.write(bytes([0x80]))
        assert await raw.code() == grpc.StatusCode.INVALID_ARGUMENT, await raw.code()
        assert await raw.details() == "Invalid request", await raw.details()
        lookup = reflection_pb2_grpc.ServerReflectionStub(channel).ServerReflectionInfo(timeout=5)
        await lookup.write(reflect.ServerReflectionRequest(list_services=""))
        assert (await lookup.read()).list_services_response.service
        await lookup.write(reflect.ServerReflectionRequest(file_by_filename="cnetboot.proto"))
        assert (await lookup.read()).file_descriptor_response.file_descriptor_proto
        from google.protobuf import descriptor_pool
        service = "cnetboot.duplex.v1.AiServiceDuplex"
        await lookup.write(reflect.ServerReflectionRequest(file_containing_symbol=service))
        files = (await lookup.read()).file_descriptor_response.file_descriptor_proto
        pool = descriptor_pool.DescriptorPool()
        for data in reversed(files):
            pool.AddSerializedFile(data)
        method = pool.FindServiceByName(service).methods_by_name["ListLlmProviders"]
        assert method.client_streaming and method.server_streaming
        await lookup.done_writing()
        assert await lookup.read() is grpc.aio.EOF
        await stream.write(pb.Empty())
        assert isinstance(await stream.read(), pb.LlmCatalogResponse)
        await stream.done_writing()
        assert await stream.read() is grpc.aio.EOF
        print("PASS late error, interactive reflection and sibling stream survival")


if __name__ == "__main__":
    for protocol in ("grpc", "http"):
        with Client("http://127.0.0.1:8080", transport=protocol) as client:
            reply = client.service("AiService").ListLlmProviders()
            assert isinstance(reply, pb.LlmCatalogResponse)
    print("PASS typed proxy over HTTP and gRPC")
    early_rejection()
    asyncio.run(run())
