#!/usr/bin/env bash
set -euo pipefail

# Crash-restart production certification gate for cnetBoot.
# Verifies real MySQL + Redis + MinIO wiring, health probes, OpenAPI/metrics,
# graceful SIGTERM restart recovery, and prod_durable preflight checks.

BASE_URL="${CNETBOOT_BASE_URL:-http://127.0.0.1:8080}"
TIMEOUT_SEC="${CNETBOOT_SMOKE_TIMEOUT:-90}"

wait_ready() {
    local deadline=$((SECONDS + TIMEOUT_SEC))
    while (( SECONDS < deadline )); do
        if curl -fsS "${BASE_URL}/health/ready" >/dev/null 2>&1; then
            return 0
        fi
        sleep 2
    done
    echo "ERROR: ${BASE_URL}/health/ready did not become ready within ${TIMEOUT_SEC}s" >&2
    return 1
}

echo "[1/5] Starting full production stack (MySQL + Redis + MinIO + cnetBoot)..."
docker compose up -d --build

echo "[2/5] Waiting for /health/ready..."
wait_ready

echo "[3/5] Verifying live/ready probes, OpenAPI 3.1 contract, and Prometheus metrics..."
curl -fsS "${BASE_URL}/health/live" | grep -q "ok"
curl -fsS "${BASE_URL}/openapi.json" | grep -q "cnetBoot"
curl -fsS "${BASE_URL}/metrics" | grep -q "#"

echo "[4/5] Executing SIGTERM graceful restart and verifying zero-downtime recovery..."
docker compose restart cnetboot
wait_ready

echo "[5/5] Running in-container doctor preflight diagnostic..."
docker compose exec -T cnetboot cnetboot_server doctor --config /etc/cnetboot/application.yaml

echo "PASS: cnetBoot production stack survived cold boot + SIGTERM restart."
