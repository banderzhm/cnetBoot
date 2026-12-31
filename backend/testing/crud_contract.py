"""Exercise the generated CRUD module through the real offline host."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    subprocess.run([sys.argv[1], "export-artifacts", "--out", directory], check=True, timeout=20)
    catalog = json.loads((root / "modules.json").read_text(encoding="utf8"))
    modules = {item["name"]: item["requires"] for item in catalog["modules"]}
    assert {"tenant", "identity"} <= set(modules["sample_crud"])
    paths = json.loads((root / "openapi.json").read_text(encoding="utf8"))["paths"]
    proto = (root / "cnetboot.proto").read_text(encoding="utf8")
    seed = (root / "rbac_seed.sql").read_text(encoding="utf8")
    for suffix, methods in [
        ("", {"get": "list", "post": "create"}),
        ("/{id}", {"delete": "delete", "get": "read", "patch": "update"}),
    ]:
        operations = paths["/api/v1/sample_crud" + suffix]
        assert operations.keys() == methods.keys(), operations.keys()
        for verb, action in methods.items():
            assert operations[verb]["operationId"] == "sample_crud_" + action
            assert f"'sample_crud:{action}'" in seed
            if catalog["rpc"]:
                assert proto.count(f"rpc SampleCrud{action.title()}(") == 1
