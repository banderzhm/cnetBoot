"""Live reload checks for a disposable copy of the CI server configuration."""
from pathlib import Path
import sys
import time
import urllib.request

path = Path(sys.argv[1])
original = path.read_text(encoding="utf8")
assert "slow_job_ms: 5000" in original and "outbox_overdue_ms: 60000" in original


def publish(text):
    candidate = path.with_suffix(".next")
    with candidate.open("x", encoding="utf8") as out:
        out.write(text)
    candidate.replace(path)


def wait_for(**expected):
    end = time.monotonic() + 8
    while time.monotonic() < end:
        with urllib.request.urlopen("http://127.0.0.1:8080/metrics", timeout=2) as reply:
            metrics = dict(line.split() for line in reply.read().decode().splitlines()
                           if line.startswith("cnetboot_") and len(line.split()) == 2)
        if all(metrics.get("cnetboot_" + k) == str(v) for k, v in expected.items()):
            return
        time.sleep(0.1)
    raise AssertionError({k: metrics.get("cnetboot_" + k) for k in expected})


wait_for(slow_job_threshold_ms=5000, config_rejected_total=0)
try:
    updated = original.replace("slow_job_ms: 5000", "slow_job_ms: 1750")
    publish(updated)
    wait_for(slow_job_threshold_ms=1750, config_applied_total=1)
    publish(original.replace("outbox_overdue_ms: 60000", "outbox_overdue_ms: -1"))
    wait_for(slow_job_threshold_ms=1750, outbox_overdue_threshold_ms=60000,
             config_rejected_total=1)
    pending = updated.replace("auto_sync_permissions: true", "auto_sync_permissions: false")
    assert pending != updated
    publish(pending)
    wait_for(config_restart_required=1, slow_job_threshold_ms=1750)
    publish(pending.replace("slow_job_ms: 1750", "slow_job_ms: 2345"))
    wait_for(config_restart_required=1, slow_job_threshold_ms=2345)
    publish(updated)
    wait_for(config_restart_required=0, slow_job_threshold_ms=1750)
    publish(updated.replace("port: 8080", "port: 18080"))
    wait_for(config_restart_required=1, slow_job_threshold_ms=1750)
finally:
    publish(original)
wait_for(slow_job_threshold_ms=5000, config_restart_required=0)
print("PASS safe reload, invalid snapshot rejection, restart-only port and rollback")
