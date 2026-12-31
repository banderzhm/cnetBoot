"""Check the scaffold exports a single shared interface without starting infrastructure."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

profile = Path(sys.argv[2])
assert not list((profile / "mapper").glob("*.xml"))
assert not list((profile / "migrations").glob("*.sql"))
subprocess.run([sys.argv[1], "doctor", "--config", "application.yaml"], cwd=profile,
               env=dict(os.environ, CNETBOOT_DATABASE_PASSWORD="test-only",
                        CNETBOOT_JWT_SECRET="test-secret-" * 5, CNETBOOT_PROFILE="dev_memory"),
               check=True, timeout=20)
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    subprocess.run([sys.argv[1], "export-artifacts", "--out", directory], check=True, timeout=20)
    catalog = json.loads((root / "modules.json").read_text(encoding="utf8"))
    assert catalog["modules"] == [{"name": "platform", "requires": []},
                                  {"name": "sample_extension", "requires": ["platform"]}]
    spec = json.loads((root / "openapi.json").read_text(encoding="utf8"))
    assert spec["info"]["title"] == "SampleExtension API"
    assert list(spec["paths"]) == ["/sample_extension/echo"]
    assert spec["paths"]["/sample_extension/echo"]["post"]["summary"] == "Echo the submitted value"
    proto = (root / "cnetboot.proto").read_text(encoding="utf8")
    if catalog["rpc"]:
        assert "rpc EchoSampleExtension" in proto, proto
