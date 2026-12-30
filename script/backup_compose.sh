#!/usr/bin/env bash
# Run against a quiesced Compose deployment. Artifacts contain sensitive data.
set -euo pipefail
umask 077
target=${1:?usage: backup_compose.sh NEW_BACKUP_DIRECTORY}
mkdir -- "$target"
target=$(cd "$target" && pwd)
docker compose exec -T mysql sh -c 'MYSQL_PWD="$MYSQL_PASSWORD" mysqldump --no-tablespaces --single-transaction --set-gtid-purged=OFF -u"$MYSQL_USER" cnetboot' > "$target/database.sql"
docker compose exec -T redis sh -ec '
    file=$(mktemp)
    trap "rm -f -- $file" EXIT
    redis-cli --rdb "$file" >&2
    redis-check-rdb "$file" >&2
    cat "$file"
' > "$target/redis.rdb"
docker compose cp cnetboot:/app/data "$target/data"
test -s "$target/database.sql"
test -s "$target/redis.rdb"
test -d "$target/data"
(cd "$target" && find database.sql redis.rdb data -type f -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS && sha256sum --check SHA256SUMS)
echo "Verified local snapshot. External S3 data and encryption keys require separate backup."
