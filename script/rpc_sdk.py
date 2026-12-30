"""Compile the exported schema and reject incompatible Protobuf changes."""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from google.protobuf import descriptor_pb2


def protoc(root, *args):
    subprocess.run([sys.executable, "-m", "grpc_tools.protoc", "-I", str(root),
                    *map(str, args)], check=True)


def descriptor(path):
    with tempfile.TemporaryDirectory() as temp:
        out = Path(temp) / "schema.pb"
        protoc(path.parent, "--descriptor_set_out=" + str(out), path)
        return descriptor_pb2.FileDescriptorSet.FromString(out.read_bytes()).file[0]


def compatible(old, new):
    if old.package != new.package:
        raise ValueError("Package changed")
    def messages(file):
        return {"." + file.package + "." + item.name: item for item in file.message_type}

    before, after = messages(old), messages(new)
    def compare(src, dst, allow_append=True):
        missing = set(src.reserved_name) - set(dst.reserved_name)
        if missing:
            raise ValueError(f"Lost reserved field names on {src.name}: {sorted(missing)}")
        nested = {item.name: item for item in dst.nested_type}
        for child in src.nested_type:
            if child.name not in nested:
                raise ValueError(f"Removed nested message {src.name}.{child.name}")
            compare(child, nested[child.name])
        fields = {f.number: f for f in dst.field}
        retired = lambda n: any(r.start <= n < r.end for r in dst.reserved_range)
        for entry in src.reserved_range:
            if not any(r.start <= entry.start and r.end >= entry.end for r in dst.reserved_range):
                raise ValueError(f"Lost reservation on {src.name}")
        for f in src.field:
            current = fields.get(f.number)
            if current is None and retired(f.number) and allow_append:
                if any(other.name == f.name for other in dst.field):
                    raise ValueError(f"Renumbered {src.name}.{f.name}")
                continue
            if current != f:
                raise ValueError(f"Changed {src.name}.{f.name} tag {f.number}")
    for name, msg in before.items():
        if name not in after:
            raise ValueError(f"Removed message {name}")
        compare(msg, after[name])
    methods = {(s.name, m.name): m for s in new.service for m in s.method}
    for service in old.service:
        for method in service.method:
            key = service.name, method.name
            current = methods.get(key)
            if not current or (current.output_type, current.server_streaming, current.client_streaming) != (
                    method.output_type, method.server_streaming, method.client_streaming):
                raise ValueError(f"Incompatible method {key}")
            if current.input_type != method.input_type:
                # The only accepted migration is adding optional URL parameters
                # to the old request while retaining all existing body tags.
                if current.input_type != "." + new.package + "." + method.name + "Request":
                    raise ValueError(f"Changed input {key}")
                source, dest = before[method.input_type], after[current.input_type]
                compare(source, dest, False)
                if any(not f.proto3_optional for f in dest.field if f.number not in {a.number for a in source.field}):
                    raise ValueError(f"Required argument added to {key}")


def generate(source, root, go):
    schema = descriptor(source)
    root.mkdir(parents=True, exist_ok=True)
    (root / "cnetboot.proto").write_bytes(source.read_bytes())
    api = root / "duplex.proto"
    lines = ['syntax = "proto3";', 'package cnetboot.duplex.v1;', 'import "cnetboot.proto";']
    for service in schema.service:
        lines.append(f"service {service.name}Duplex {{")
        for method in service.method:
            lines.append(f"  rpc {method.name}(stream {method.input_type}) returns (stream {method.output_type});")
        lines.append("}")
    api.write_text("\n".join(lines) + "\n", encoding="utf8")
    py = root / "python"
    py.mkdir(exist_ok=True)
    (py / "rpc_duplex.py").write_bytes(Path(__file__).with_name("rpc_duplex.py").read_bytes())
    openapi = source.with_name("openapi.json")
    if openapi.exists():
        paths = json.loads(openapi.read_text(encoding="utf8"))["paths"]
        routes = {op["x-grpc-path"]: [verb.upper(), path,
                  [[p["name"], p["in"]] for p in op.get("parameters", []) if p["in"] in ("query", "path")]]
                  for path, methods in paths.items() for verb, op in methods.items() if "x-grpc-path" in op}
        (py / "routes.json").write_text(json.dumps(routes, indent=2), encoding="utf8")
        (py / "rpc_proxy.py").write_bytes(Path(__file__).with_name("rpc_proxy.py").read_bytes())
    files = [root / "cnetboot.proto", api]
    protoc(root, "--python_out=" + str(py), "--pyi_out=" + str(py),
           "--grpc_python_out=" + str(py), "--include_imports",
           "--descriptor_set_out=" + str(root / "cnetboot.pb"), *files)
    if go:
        target = root / "go"
        target.mkdir(exist_ok=True)
        options = ["paths=source_relative", "Mcnetboot.proto=cnetboot.local/sdk;rpc",
                   "Mduplex.proto=cnetboot.local/sdk;rpc"]
        protoc(root, "--go_out=" + str(target), "--go-grpc_out=" + str(target),
               "--go_opt=" + ",".join(options), "--go-grpc_opt=" + ",".join(options), *files)
        (target / "go.mod").write_text(
            "module cnetboot.local/sdk\n\ngo 1.23\n\nrequire (\n"
            " google.golang.org/grpc v1.75.1\n google.golang.org/protobuf v1.36.8\n)\n", encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("proto", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--go", action="store_true")
    parser.add_argument("--locked", action="store_true")
    args = parser.parse_args()
    if args.baseline:
        compatible(descriptor(args.baseline.resolve()), descriptor(args.proto.resolve()))
        if args.locked and args.proto.read_text() != args.baseline.read_text():
            raise SystemExit("Unpublished contract change. Run the cnetboot_update_proto target.")
        print("PASS protobuf compatibility")
    if args.out:
        generate(args.proto.resolve(), args.out.resolve(), args.go)
