"""Typed unary client using one service API over gRPC or HTTP Protobuf."""
import http.client
import json
from pathlib import Path
from urllib.parse import quote, urlencode, urlsplit

import grpc
import cnetboot_pb2
import cnetboot_pb2_grpc
from google.protobuf.message_factory import GetMessageClass


class Client:
    """Use one instance per worker. Plaintext endpoints are for local testing."""

    def __init__(self, url, *, transport="grpc", metadata=(), timeout=5):
        host = urlsplit(url)
        if host.scheme not in ("http", "https") or not host.hostname or host.path not in ("", "/"):
            raise ValueError("Provide an HTTP(S) origin")
        if host.username or host.password or host.query or host.fragment:
            raise ValueError("Unexpected credentials, query or fragment")
        self.metadata = tuple(metadata)
        self.timeout = timeout
        self.transport = transport
        self.host = host
        self.channel = None
        self.conn = None
        if transport == "grpc":
            server = host.netloc if host.port else host.netloc + (":443" if host.scheme == "https" else ":80")
            self.channel = (grpc.secure_channel(server, grpc.ssl_channel_credentials())
                            if host.scheme == "https" else grpc.insecure_channel(server))
        elif transport == "http":
            self.routes = json.loads(Path(__file__).with_name("routes.json").read_text(encoding="utf8"))
        else:
            raise ValueError("Unknown transport")

    def close(self):
        if self.channel:
            self.channel.close()
        if self.conn:
            self.conn.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def service(self, name):
        descriptor = cnetboot_pb2.DESCRIPTOR.services_by_name[name]
        stub = getattr(cnetboot_pb2_grpc, name + "Stub")(self.channel) if self.channel else None
        owner = self

        class Proxy:
            def __getattr__(self, method):
                rpc = descriptor.methods_by_name[method]
                def call(request=None, *, metadata=(), timeout=None):
                    if request is None:
                        request = GetMessageClass(rpc.input_type)()
                    if request.DESCRIPTOR.full_name != rpc.input_type.full_name:
                        raise TypeError(rpc.input_type.full_name)
                    headers = dict(owner.metadata)
                    headers.update(metadata)
                    limit = owner.timeout if timeout is None else timeout
                    if stub:
                        return getattr(stub, method)(request, metadata=tuple(headers.items()), timeout=limit)
                    return owner._http(rpc, request, headers, limit)
                return call
        return Proxy()

    def _http(self, rpc, request, headers, timeout):
        key = "/" + rpc.containing_service.full_name + "/" + rpc.name
        method, path, params = self.routes[key]
        payload = type(request)()
        payload.CopyFrom(request)
        query = {}
        for name, where in params:
            if name not in payload.DESCRIPTOR.fields_by_name:
                continue
            if payload.HasField(name):
                value = str(getattr(payload, name))
                if where == "path":
                    if value in ("", ".", "..") or "/" in value:
                        raise ValueError(name)
                    path = path.replace("{" + name + "}", quote(value, safe=""))
                else:
                    query[name] = value
                payload.ClearField(name)
        if "{" in path:
            raise ValueError("Missing path parameter")
        if query:
            path += "?" + urlencode(query)
        headers["Accept"] = "application/x-protobuf"
        headers["Content-Type"] = headers["Accept"]
        if self.conn is None or self.conn.timeout != timeout:
            if self.conn:
                self.conn.close()
            cls = http.client.HTTPSConnection if self.host.scheme == "https" else http.client.HTTPConnection
            self.conn = cls(self.host.hostname, self.host.port, timeout=timeout)
        self.conn.request(method, path, payload.SerializeToString(), headers)
        response = self.conn.getresponse()
        body = response.read()
        if response.status // 100 != 2:
            raise RuntimeError(f"{rpc.full_name} returned HTTP {response.status}")
        return GetMessageClass(rpc.output_type).FromString(body)
