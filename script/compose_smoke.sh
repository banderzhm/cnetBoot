#!/usr/bin/env bash
# Use a new, isolated project. No host ports or existing databases are used.
set -euo pipefail
cd "$(dirname "$0")/.."
export CNETBOOT_TEST_IMAGE=${1:?usage: compose_smoke.sh IMAGE_TAG}
export CNETBOOT_DATABASE_PASSWORD=$(openssl rand -hex 24)
export CNETBOOT_JWT_SECRET=$(openssl rand -hex 40)
export CNETBOOT_VAULT_KEY=$(openssl rand -hex 16)
export CNETBOOT_PROFILE=dev_memory
work=$(mktemp -d)
project="bootcheck$(openssl rand -hex 6)"
cat > "$work/override.yaml" <<'EOF'
services:
  mysql:
    ports: !reset []
  redis:
    ports: !reset []
  cnetboot:
    image: ${CNETBOOT_TEST_IMAGE}
    ports: !reset []
EOF
dc=(docker compose -p "$project" -f docker-compose.yml -f "$work/override.yaml")
cleanup() {
    "${dc[@]}" down -v --remove-orphans
    rm -rf -- "$work"
}
trap cleanup EXIT
if ! "${dc[@]}" up -d --no-build --wait --wait-timeout 150; then
    "${dc[@]}" logs --tail 25 cnetboot
    exit 1
fi
"${dc[@]}" exec -T cnetboot curl -fsS http://127.0.0.1:8080/metrics > "$work/metrics"
grep -E '^cnetboot_(outbox|job_|billing_)' "$work/metrics"
grep -q '^cnetboot_outbox_probe_ok 1' "$work/metrics"
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_PASSWORD" mysql -u"$MYSQL_USER" cnetboot' < backend/migrations/V014__outbox_delivery.sql
"${dc[@]}" exec -T redis redis-cli SET bootcheck persisted
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_PASSWORD" mysql -u"$MYSQL_USER" cnetboot -e "CREATE TABLE recovery_probe (n INT); INSERT INTO recovery_probe VALUES (42)"'
"${dc[@]}" down
"${dc[@]}" up -d --no-build --wait --wait-timeout 150
test "$("${dc[@]}" exec -T redis redis-cli GET bootcheck)" = persisted
"${dc[@]}" exec -T redis sh -c 'redis-cli --rdb /tmp/verify.rdb && redis-check-rdb /tmp/verify.rdb'
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_PASSWORD" mysql -u"$MYSQL_USER" cnetboot -N -e "SELECT n FROM recovery_probe"' | grep -qx 42
COMPOSE_PROJECT_NAME="$project" COMPOSE_FILE="$PWD/docker-compose.yml:$work/override.yaml" \
    bash script/backup_compose.sh "$work/snapshot"
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot -e "CREATE DATABASE restore_probe"'
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot restore_probe' < "$work/snapshot/database.sql"
"${dc[@]}" exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot restore_probe -N -e "SELECT n FROM recovery_probe; SELECT MAX(version) FROM schema_migrations"' > "$work/restored"
grep -qx 42 "$work/restored"
expected=$(find backend/migrations -name 'V*__*.sql' -printf '%f\n' | sort -V | tail -1)
version=${expected%%__*}
grep -qx "$((10#${version#V}))" "$work/restored"
echo "PASS image readiness, metrics, MySQL/Redis volume recovery and independent SQL restore"
