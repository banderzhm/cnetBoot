#!/usr/bin/env bash
set -euo pipefail

# Live Docker chaos verification for cnetBoot:
#   --mysql : MySQL 8.4 mid-flight container restart auto-recovery + SIGTERM drain
#   --mq    : RabbitMQ 3 (AMQP 0-9-1), RabbitMQ 4 (AMQP 0-9-1 & AMQP 1.0 + restart jitter),
#             Mosquitto 2 (MQTT + restart jitter), and Apache Kafka 3.9 KRaft
#   --all   : Run both suites (default)

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${CNETBOOT_BUILD_DIR:-$root/backend/build-clang}"
server_bin="$build_dir/cnetboot_server"
mq_test_bin="$build_dir/testing/cnetboot_mq_brokers_test"

mode="${1:---all}"
case "$mode" in
    --mysql|--mq|--all) ;;
    -h|--help)
        echo "Usage: $0 [--mysql | --mq | --all]"
        exit 0
        ;;
    *)
        echo "Unknown option: $mode (expected --mysql, --mq, or --all)" >&2
        exit 2
        ;;
esac

for tool in docker curl; do
    command -v "$tool" >/dev/null || { echo "Missing required tool: $tool" >&2; exit 1; }
done

server_pid=""
cleanup() {
    if [[ -n "$server_pid" ]]; then
        kill -TERM "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi
    docker rm -f \
        cnetboot-chaos-rabbit3 \
        cnetboot-chaos-rabbit4 \
        cnetboot-chaos-mqtt \
        cnetboot-chaos-kafka >/dev/null 2>&1 || true
    (cd "$root" && docker compose down >/dev/null 2>&1) || true
    rm -f /tmp/cnetboot-chaos-mosquitto.conf /tmp/cnetboot-chaos-server.log /tmp/cnetboot-chaos-ready.json
}
trap cleanup EXIT

wait_port() {
    local name="$1" port="$2"
    for _ in $(seq 1 60); do
        if (echo >/dev/tcp/127.0.0.1/"$port") 2>/dev/null; then
            echo "  ready: $name (:$port)"
            return 0
        fi
        sleep 1
    done
    echo "ERROR: $name (:$port) did not become ready" >&2
    return 1
}

wait_rabbit() {
    local name="$1"
    sleep 3
    for _ in $(seq 1 40); do
        if docker exec -u rabbitmq "$name" rabbitmq-diagnostics -q check_port_connectivity >/dev/null 2>&1; then
            echo "  ready: $name"
            return 0
        fi
        sleep 1
    done
    echo "ERROR: $name did not become ready" >&2
    docker logs --tail 20 "$name" >&2 || true
    return 1
}

run_mysql_chaos() {
    [[ -x "$server_bin" ]] || { echo "Missing server binary: $server_bin" >&2; exit 1; }

    export CNETBOOT_DATABASE_PASSWORD="${CNETBOOT_DATABASE_PASSWORD:-cnetboot_dev_password}"
    export CNETBOOT_JWT_SECRET="${CNETBOOT_JWT_SECRET:-chaos-test-secret-0123456789abcdef0123456789}"
    export CNETBOOT_VAULT_KEY="${CNETBOOT_VAULT_KEY:-chaos-test-vault-master-key-0123456789abcdef}"

    echo "=== [MySQL Chaos] Starting MySQL 8.4 + Redis 7 via docker compose ==="
    (cd "$root" && docker compose up -d mysql redis --wait >/dev/null)

    echo "=== [MySQL Chaos] Booting cnetboot_server ==="
    (cd "$build_dir" && ./cnetboot_server serve --config application.yaml > /tmp/cnetboot-chaos-server.log 2>&1) &
    server_pid=$!

    local ready=0
    for _ in $(seq 1 40); do
        if curl -fsS http://127.0.0.1:8080/health/ready >/dev/null 2>&1; then
            ready=1
            break
        fi
        sleep 0.5
    done
    if [[ "$ready" != "1" ]]; then
        echo "FAIL: cnetboot_server failed initial /health/ready" >&2
        cat /tmp/cnetboot-chaos-server.log >&2
        exit 1
    fi
    echo "  initial /health/ready: $(curl -fsS http://127.0.0.1:8080/health/ready)"

    local mysql_container
    mysql_container="$(cd "$root" && docker compose ps -q mysql)"
    echo "=== [MySQL Chaos] Restarting MySQL container while cnetboot_server stays alive ==="
    docker restart "$mysql_container" >/dev/null

    for _ in $(seq 1 60); do
        if docker exec "$mysql_container" mysqladmin ping -h 127.0.0.1 -uroot "-p${CNETBOOT_DATABASE_PASSWORD}" >/dev/null 2>&1; then
            echo "  mysql container back online"
            break
        fi
        sleep 1
    done

    local recovered=0
    for _ in $(seq 1 60); do
        if curl -fsS http://127.0.0.1:8080/health/ready > /tmp/cnetboot-chaos-ready.json 2>/dev/null; then
            recovered=1
            break
        fi
        sleep 1
    done
    if [[ "$recovered" != "1" ]]; then
        echo "FAIL: cnetboot_server did not auto-recover /health/ready after MySQL restart" >&2
        cat /tmp/cnetboot-chaos-server.log >&2
        exit 1
    fi
    echo "  recovered /health/ready: $(cat /tmp/cnetboot-chaos-ready.json)"

    echo "=== [MySQL Chaos] Sending SIGTERM for graceful drain ==="
    kill -TERM "$server_pid"
    wait "$server_pid"
    server_pid=""
    (cd "$root" && docker compose down >/dev/null 2>&1) || true
    echo "PASS: MySQL mid-flight restart auto-recovery and graceful drain verified."
}

run_mq_chaos() {
    [[ -x "$mq_test_bin" ]] || {
        echo "Missing MQ broker test binary: $mq_test_bin (build with CNETBOOT_BUILD_TESTING=ON and CNETBOOT_ENABLE_MQ_PROTOCOLS=1)" >&2
        exit 1
    }

    cat > /tmp/cnetboot-chaos-mosquitto.conf <<'EOF'
listener 1883 0.0.0.0
allow_anonymous true
EOF

    echo "=== [MQ Chaos 1/5] RabbitMQ 3 (AMQP 0-9-1) ==="
    docker run -d --name cnetboot-chaos-rabbit3 -p 5672:5672 \
        -e RABBITMQ_DEFAULT_USER=cnetboot -e RABBITMQ_DEFAULT_PASS=cnetboot \
        rabbitmq:3-alpine >/dev/null
    wait_rabbit cnetboot-chaos-rabbit3
    CNETBOOT_TEST_AMQP_URL="amqp://127.0.0.1:5672" \
    CNETBOOT_TEST_MQ_USER="cnetboot" CNETBOOT_TEST_MQ_PASS="cnetboot" \
        "$mq_test_bin"
    docker rm -f cnetboot-chaos-rabbit3 >/dev/null

    echo "=== [MQ Chaos 2/5] RabbitMQ 4 (AMQP 0-9-1 + live restart jitter) ==="
    docker run -d --name cnetboot-chaos-rabbit4 -p 5672:5672 \
        -e RABBITMQ_DEFAULT_USER=cnetboot -e RABBITMQ_DEFAULT_PASS=cnetboot \
        rabbitmq:4-alpine >/dev/null
    wait_rabbit cnetboot-chaos-rabbit4

    local jitter_rabbit
    jitter_rabbit="docker restart cnetboot-chaos-rabbit4 >/dev/null && sleep 3 && for i in \$(seq 1 40); do docker exec -u rabbitmq cnetboot-chaos-rabbit4 rabbitmq-diagnostics -q check_port_connectivity >/dev/null 2>&1 && break; sleep 1; done"
    CNETBOOT_TEST_AMQP_URL="amqp://127.0.0.1:5672" \
    CNETBOOT_TEST_MQ_USER="cnetboot" CNETBOOT_TEST_MQ_PASS="cnetboot" \
    CNETBOOT_TEST_MQ_PREFIX="cnetboot-amqp10" \
    CNETBOOT_TEST_MQ_TOPIC="events" \
    CNETBOOT_TEST_JITTER_CMD="$jitter_rabbit" \
        "$mq_test_bin"

    echo "=== [MQ Chaos 3/5] RabbitMQ 4 (Native AMQP 1.0 + live restart jitter) ==="
    CNETBOOT_TEST_AMQP10_URL="amqp://127.0.0.1:5672" \
    CNETBOOT_TEST_MQ_USER="cnetboot" CNETBOOT_TEST_MQ_PASS="cnetboot" \
    CNETBOOT_TEST_MQ_PREFIX="cnetboot-amqp10" \
    CNETBOOT_TEST_MQ_TOPIC="events" \
    CNETBOOT_TEST_JITTER_CMD="$jitter_rabbit" \
        "$mq_test_bin"
    docker rm -f cnetboot-chaos-rabbit4 >/dev/null

    echo "=== [MQ Chaos 4/5] Mosquitto 2 (MQTT + live restart jitter) ==="
    docker run -d --name cnetboot-chaos-mqtt -p 1883:1883 \
        -v /tmp/cnetboot-chaos-mosquitto.conf:/mosquitto/config/mosquitto.conf:ro \
        eclipse-mosquitto:2 >/dev/null
    wait_port "Mosquitto MQTT" 1883

    local jitter_mqtt
    jitter_mqtt="docker restart cnetboot-chaos-mqtt >/dev/null && for i in \$(seq 1 20); do (echo >/dev/tcp/127.0.0.1/1883) 2>/dev/null && break; sleep 0.5; done"
    CNETBOOT_TEST_MQTT_URL="mqtt://127.0.0.1:1883" \
    CNETBOOT_TEST_JITTER_CMD="$jitter_mqtt" \
        "$mq_test_bin"
    docker rm -f cnetboot-chaos-mqtt >/dev/null

    echo "=== [MQ Chaos 5/5] Apache Kafka 3.9 KRaft ==="
    docker run -d --name cnetboot-chaos-kafka -p 9092:9092 \
        -e KAFKA_NODE_ID=1 \
        -e KAFKA_PROCESS_ROLES=broker,controller \
        -e KAFKA_LISTENERS=PLAINTEXT://:9092,CONTROLLER://:9093 \
        -e KAFKA_ADVERTISED_LISTENERS=PLAINTEXT://127.0.0.1:9092 \
        -e KAFKA_CONTROLLER_LISTENER_NAMES=CONTROLLER \
        -e KAFKA_LISTENER_SECURITY_PROTOCOL_MAP=CONTROLLER:PLAINTEXT,PLAINTEXT:PLAINTEXT \
        -e KAFKA_CONTROLLER_QUORUM_VOTERS=1@localhost:9093 \
        -e KAFKA_OFFSETS_TOPIC_REPLICATION_FACTOR=1 \
        -e KAFKA_TRANSACTION_STATE_LOG_REPLICATION_FACTOR=1 \
        -e KAFKA_TRANSACTION_STATE_LOG_MIN_ISR=1 \
        -e KAFKA_AUTO_CREATE_TOPICS_ENABLE=true \
        apache/kafka:3.9.0 >/dev/null
    wait_port "Apache Kafka" 9092
    sleep 3
    CNETBOOT_TEST_KAFKA_URL="kafka://127.0.0.1:9092" \
        "$mq_test_bin"
    docker rm -f cnetboot-chaos-kafka >/dev/null
    echo "PASS: All MQ brokers (AMQP 0-9-1, AMQP 1.0, MQTT, Kafka) and restart jitter tests verified."
}

if [[ "$mode" == "--mysql" || "$mode" == "--all" ]]; then
    run_mysql_chaos
fi
if [[ "$mode" == "--mq" || "$mode" == "--all" ]]; then
    run_mq_chaos
fi
