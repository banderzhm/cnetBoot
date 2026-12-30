"""Run against an isolated cnetBoot instance with a consumer role and test rate limits.

Usage: python wire_interop.py /path/to/exported/cnetboot.proto
Requires grpcio, grpcio-tools and h2. Creates disposable accounts on loopback.
"""
import base64
import http.client
import json
import os
from pathlib import Path
import secrets
import socket
import sys
import tempfile

import grpc
from grpc_tools import protoc
from h2.connection import H2Connection
from h2.events import DataReceived, ResponseReceived, StreamEnded, TrailersReceived


def post(path, data, content="application/json", accept="application/json", status=200):
    conn = http.client.HTTPConnection("127.0.0.1", 8080, timeout=5)
    try:
        conn.request("POST", path, data, {"Content-Type": content, "Accept": accept})
        response = conn.getresponse()
        body = response.read()
        assert response.status == status, (path, response.status, status)
        return response.getheader("content-type", "").split(";")[0], body
    finally:
        conn.close()


def grpc_error(method, request, expected):
    try:
        method(request, timeout=4)
    except grpc.RpcError as exc:
        assert exc.code() == expected, (exc.code(), expected)
        return
    raise AssertionError("unexpected RPC success")


def framed_json(data):
    body = json.dumps(data).encode()
    frame = b"\0" + len(body).to_bytes(4, "big") + body
    conn = H2Connection()
    conn.initiate_connection()
    conn.send_headers(1, [(":method", "POST"), (":authority", "127.0.0.1:8080"),
                          (":scheme", "http"), (":path", "/api/auth/register"),
                          ("te", "trailers"), ("content-type", "application/grpc+json")])
    conn.send_data(1, frame, end_stream=True)
    headers = {}
    payload = bytearray()
    with socket.create_connection(("127.0.0.1", 8080), timeout=5) as sock:
        sock.sendall(conn.data_to_send())
        while True:
            chunk = sock.recv(65536)
            assert chunk, "incomplete HTTP/2 stream"
            for event in conn.receive_data(chunk):
                if isinstance(event, (ResponseReceived, TrailersReceived)):
                    headers.update(event.headers)
                if isinstance(event, DataReceived):
                    payload.extend(event.data)
                if isinstance(event, StreamEnded):
                    assert headers[b":status"] == b"200"
                    assert headers[b"content-type"] == b"application/grpc+json"
                    assert headers[b"grpc-status"] == b"0"
                    assert payload[0] == 0 and int.from_bytes(payload[1:5], "big") == len(payload) - 5
                    return json.loads(payload[5:])


def run(pb, api):
    prefix = secrets.token_hex(6)
    password = "Auth-X5-" + secrets.token_hex(10)
    path = "/api/auth/register"
    binary = "application/x-protobuf"
    with grpc.insecure_channel("127.0.0.1:8080") as channel:
        health = channel.unary_unary("/grpc.health.v1.Health/Check")
        assert health(b"", timeout=4) == b"\x08\x01"
        if os.environ.get("CNETBOOT_GRPC_REFLECTION") == "1":
            from grpc_reflection.v1alpha import reflection_pb2 as reflect, reflection_pb2_grpc
            from google.protobuf import descriptor_pb2, descriptor_pool
            reflection = reflection_pb2_grpc.ServerReflectionStub(channel)
            replies = list(reflection.ServerReflectionInfo(iter([
                reflect.ServerReflectionRequest(list_services=""),
                reflect.ServerReflectionRequest(file_containing_symbol="cnetboot.v1.AuthService.Login"),
                reflect.ServerReflectionRequest(file_by_filename="cnetboot.proto")]), timeout=4))
            assert any(item.name == "cnetboot.v1.AuthService" for item in replies[0].list_services_response.service)
            descriptor = replies[1].file_descriptor_response.file_descriptor_proto[0]
            assert descriptor == replies[2].file_descriptor_response.file_descriptor_proto[0]
            pool = descriptor_pool.DescriptorPool()
            pool.AddSerializedFile(descriptor)
            assert pool.FindServiceByName("cnetboot.v1.AuthService").methods_by_name["Login"].input_type.name == "LoginRequest"
            print("PASS health, reflection list and usable descriptor")
        auth = api.AuthServiceStub(channel)
        catalog = api.AiServiceStub(channel).ListLlmProviders(pb.Empty(), timeout=4)
        assert isinstance(catalog, pb.LlmCatalogResponse)
        chat = api.ChatServiceStub(channel)
        grpc_error(chat.CreateChatSession, pb.ChatSessionRequest(temperature=0.25),
                   grpc.StatusCode.UNAUTHENTICATED)
        print("PASS inferred AI and protected chat RPCs")
        for i in range(6):
            email = f"{prefix}{i}@example.org"
            data = dict(email=email, password=password)
            req = pb.EmailRequest(**data)
            if i == 0:
                reply = auth.Register(req, timeout=4)
                assert reply.email == email and not reply.email_verified
            elif i == 1:
                ct, result = post(path, json.dumps(data), accept=binary)
                assert ct == binary and pb.EmailReply.FromString(result).email == email
            elif i == 2:
                ct, result = post(path, req.SerializeToString(), binary)
                assert ct == "application/json" and json.loads(result)["email"] == email
            elif i == 3:
                ct, result = post(path, json.dumps(data))
                assert ct == "application/json" and json.loads(result)["emailVerified"] is False
            elif i == 4:
                assert framed_json(data)["email"] == email
            else:
                ct, result = post(path, req.SerializeToString(), binary, "*/*")
                assert ct == binary and pb.EmailReply.FromString(result).email == email

            login = pb.LoginRequest(username=email, password=password)
            if i == 0:
                call = channel.unary_unary("/api/auth/login",
                    request_serializer=pb.LoginRequest.SerializeToString,
                    response_deserializer=pb.TokenReply.FromString)
                token = call(login, timeout=4)
                grpc_error(auth.Login, login, grpc.StatusCode.ALREADY_EXISTS)
            elif i == 1:
                ct, result = post("/api/auth/login", login.SerializeToString(), binary, binary)
                assert ct == binary
                token = pb.TokenReply.FromString(result)
            elif i == 2:
                ct, result = post("/api/auth/login", json.dumps(dict(username=email, password=password)))
                assert ct == "application/json" and json.loads(result)["accessToken"]
                continue
            else:
                token = auth.Login(login, timeout=4)
            assert token.access_token and token.refresh_token and token.expires_in > 0
        print("PASS six registration/login paths, JSON, protobuf HTTP, gRPC, grpc+json and alias deduplication")
        renewed = auth.Refresh(pb.RefreshRequest(refresh_token=token.refresh_token), timeout=4)
        assert renewed.access_token and renewed.refresh_token
        metadata = (("authorization", "Bearer " + renewed.access_token),)
        subject = str(json.loads(base64.urlsafe_b64decode(
            renewed.access_token.split(".")[1] + "==="))["sub"])
        system = api.SystemServiceStub(channel)
        snapshot = system.GetUserAuthorization(pb.Empty(), timeout=4,
            metadata=metadata + (("x-cnetboot-path-id", subject),))
        assert snapshot.user_id == int(subject)
        typed = system.GetUserAuthorization(pb.GetUserAuthorizationRequest(id=subject),
                                             timeout=4, metadata=metadata)
        assert typed == snapshot
        if os.environ.get("CNETBOOT_TEST_NATIVE_STREAMS") == "1":
            lookup = channel.stream_stream("/cnetboot.duplex.v1.SystemServiceDuplex/GetUserAuthorization",
                request_serializer=pb.GetUserAuthorizationRequest.SerializeToString,
                response_deserializer=pb.AuthorizationDto.FromString)
            messages = (pb.GetUserAuthorizationRequest(id=subject) for _ in range(2))
            assert list(lookup(messages, timeout=5, metadata=metadata)) == [snapshot, snapshot]
            print("PASS native authenticated stream, typed path and shared authorization DTO")
        try:
            system.GetUserAuthorization(pb.GetUserAuthorizationRequest(id=subject), timeout=4,
                metadata=metadata + (("x-cnetboot-path-id", "different"),))
        except grpc.RpcError as exc:
            assert exc.code() == grpc.StatusCode.INVALID_ARGUMENT
        else:
            raise AssertionError("ambiguous ID accepted")
        print("PASS typed path and legacy metadata agreement")
        try:
            system.GetUserAuthorization(pb.Empty(), timeout=4,
                metadata=metadata + (("x-cnetboot-path-id", str(int(subject) + 1)),))
        except grpc.RpcError as exc:
            assert exc.code() == grpc.StatusCode.PERMISSION_DENIED, exc.code()
        else:
            raise AssertionError("cross-user access was granted")
        print("PASS typed nested authorization reply, path metadata and ownership")
        assert auth.Logout(pb.Empty(), timeout=4, metadata=metadata).revoked
        grpc_error(auth.Logout, pb.Empty(), grpc.StatusCode.UNAUTHENTICATED)
        print("PASS refresh and authenticated logout")
        # A body-less JSON request must still accept the session bearer token.
        login = auth.Login(pb.LoginRequest(username=f"{prefix}1@example.org", password=password), timeout=4)
        conn = http.client.HTTPConnection("127.0.0.1", 8080, timeout=5)
        try:
            for action in ("refresh", "logout"):
                conn.request("POST", "/api/auth/" + action, b"",
                             {"Authorization": "Bearer " + login.access_token})
                response = conn.getresponse()
                result = json.loads(response.read())
                assert response.status == 200, (action, response.status)
                if action == "refresh":
                    login.access_token = result["accessToken"]
                else:
                    assert result["revoked"]
        finally:
            conn.close()
        print("PASS body-less JSON refresh and logout after RPC login")
        grpc_error(auth.Register, pb.EmailRequest(), grpc.StatusCode.INVALID_ARGUMENT)
        grpc_error(auth.ClaimGuest, req, grpc.StatusCode.UNAUTHENTICATED)
        grpc_error(channel.unary_unary("/cnetboot.v1.AuthService/Register"),
                   b"\x0a\x20x", grpc.StatusCode.INVALID_ARGUMENT)
        post(path, b"\x0a\x20x", binary, status=400)
        post(path, "{}", "text/plain", status=415)
        post(path, "{}", accept="application/xml", status=406)
        post(path, "{}", accept="application/json;q=0,*/*;q=0", status=406)
        post(path, "{}", "application/grpc", status=415)
        post("/cnetboot.v1.AuthService/Register", "{}", status=415)
        print("PASS authentication, validation, malformed input and media negotiation")
        conn = http.client.HTTPConnection("127.0.0.1", 8080, timeout=5)
        conn.request("GET", "/metrics")
        metrics = conn.getresponse().read()
        assert b'cnetboot_rpc_completed_total{service="cnetboot.v1.AuthService",method="Login"}' in metrics
        conn.close()
        if os.environ.get("CNETBOOT_TEST_NATIVE_STREAMS") == "1":
            prefix = b'cnetboot_rpc_stream_messages_total{service="cnetboot.v1.SystemService",method="GetUserAuthorization"} '
            assert any(line.startswith(prefix) and int(line[len(prefix):]) >= 2 for line in metrics.splitlines())
            assert b'cnetboot_rpc_stream_first_reply_seconds_count' in metrics
            assert b'cnetboot_rpc_in_flight{service="cnetboot.v1.SystemService",method="GetUserAuthorization"} 0' in metrics
        print("PASS method metrics")


if __name__ == "__main__":
    source = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as output:
        rc = protoc.main(["protoc", "-I" + str(source.parent), "--python_out=" + output,
                          "--grpc_python_out=" + output, str(source)])
        if rc:
            raise SystemExit(rc)
        sys.path.insert(0, output)
        import cnetboot_pb2
        import cnetboot_pb2_grpc
        run(cnetboot_pb2, cnetboot_pb2_grpc)
