"""Live reload checks for a disposable copy of the CI server configuration."""
from pathlib import Path
import json
import secrets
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
    sql = updated.replace("  sql_debug_log: false", "  sql_debug_log: true")
    assert sql != updated
    publish(sql.replace("auto_sync_permissions: true", "auto_sync_permissions: false"))
    wait_for(sql_debug_threshold_ms=200, config_restart_required=1)
    publish(sql)
    wait_for(sql_debug_threshold_ms=200, config_restart_required=0)
    publish(sql.replace("slow_query_threshold_ms: 200", "slow_query_threshold_ms: 0"))
    wait_for(sql_debug_threshold_ms=200, config_rejected_total=2)
    publish(sql.replace("slow_query_threshold_ms: 200", "slow_query_threshold_ms: 500"))
    wait_for(sql_debug_threshold_ms=500, config_restart_required=0)
    if len(sys.argv) > 2:
        log = Path(sys.argv[2])
        def statements():
            return [line for line in log.read_text(encoding="utf8", errors="replace").splitlines()
                    if "[SQL" in line and "sys_user" in line.lower()]
        def register():
            email = secrets.token_hex(8) + "@example.org"
            body = dict(email=email, password="Auth-X5-" + secrets.token_hex(10))
            request = urllib.request.Request("http://127.0.0.1:8080/api/auth/register",
                data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
            with urllib.request.urlopen(request, timeout=5) as reply:
                assert reply.status in (200, 201)
            return email
        email = register()
        for _ in range(50):
            if statements():
                break
            time.sleep(0.1)
        assert statements(), "no SQL was printed by the ORM"
        assert all(email not in line for line in statements())
    publish(updated)
    wait_for(sql_debug_threshold_ms=0, config_restart_required=0)
    if len(sys.argv) > 2:
        time.sleep(0.5)
        before = statements()
        register()
        time.sleep(0.5)
        assert statements() == before, "SQL logging continued after disabling"
    publish(updated.replace("port: 8080", "port: 18080"))
    wait_for(config_restart_required=1, slow_job_threshold_ms=1750)
finally:
    publish(original)
wait_for(slow_job_threshold_ms=5000, config_restart_required=0)
print("PASS SQL debug toggles, threshold changes, invalid snapshot rejection, pending restart and rollback")
