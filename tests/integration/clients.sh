#!/bin/bash
# Client operations against real servers: starts Redis, RabbitMQ, Kafka, MySQL
# and PostgreSQL in Docker on their usual ports, runs the suite (whose client
# tests skip without a server) against them with both function hooks, and
# stops them.
# usage: tests/integration/clients.sh [php binary]
#   The tests skip a client whose extension is not loaded: rdkafka and amqp
#   are usually installed separately. Needs docker, and the ports 3306, 5432,
#   5672, 6379 and 9092 free.
set -euo pipefail
PHP=${1:-php}
cd "$(dirname "$0")/../.."
NAMES="pp-redis pp-rabbit pp-kafka pp-mysql pp-pg"
trap 'docker rm -f $NAMES >/dev/null 2>&1 || true' EXIT
docker rm -f $NAMES >/dev/null 2>&1 || true
docker run -d --name pp-redis -p 6379:6379 redis:7-alpine >/dev/null
docker run -d --name pp-rabbit -p 5672:5672 rabbitmq:3-alpine >/dev/null
docker run -d --name pp-kafka -p 9092:9092 -e KAFKA_NODE_ID=1 -e KAFKA_PROCESS_ROLES=broker,controller \
  -e KAFKA_LISTENERS=PLAINTEXT://:9092,CONTROLLER://:9093 -e KAFKA_ADVERTISED_LISTENERS=PLAINTEXT://localhost:9092 \
  -e KAFKA_CONTROLLER_LISTENER_NAMES=CONTROLLER -e KAFKA_CONTROLLER_QUORUM_VOTERS=1@localhost:9093 \
  -e KAFKA_LISTENER_SECURITY_PROTOCOL_MAP=CONTROLLER:PLAINTEXT,PLAINTEXT:PLAINTEXT \
  -e KAFKA_OFFSETS_TOPIC_REPLICATION_FACTOR=1 -e KAFKA_GROUP_INITIAL_REBALANCE_DELAY_MS=0 apache/kafka:3.8.0 >/dev/null
docker run -d --name pp-mysql -p 3306:3306 -e MYSQL_ROOT_PASSWORD=pw -e MYSQL_DATABASE=app mysql:8.4 >/dev/null
docker run -d --name pp-pg -p 5432:5432 -e POSTGRES_PASSWORD=pw postgres:16-alpine >/dev/null

up() { # host port: the server accepts connections
  for _ in $(seq 120); do (echo > "/dev/tcp/$1/$2") 2>/dev/null && return 0; sleep 1; done
  echo "FAIL: nothing on $1:$2"; exit 1
}
up 127.0.0.1 6379; up 127.0.0.1 5672; up 127.0.0.1 9092; up 127.0.0.1 3306; up 127.0.0.1 5432
# a port opens before the server is ready: wait for answers
for _ in $(seq 60); do docker exec pp-mysql mysqladmin -uroot -ppw ping >/dev/null 2>&1 && break; sleep 1; done
for _ in $(seq 60); do docker exec pp-rabbit rabbitmq-diagnostics -q check_port_connectivity >/dev/null 2>&1 && break; sleep 1; done
for _ in $(seq 60); do docker exec pp-pg pg_isready -q >/dev/null 2>&1 && break; sleep 1; done

D=$("$PHP" -r 'echo ini_get("extension_dir");')
EXT=""
for e in pdo pdo_sqlite mysqlnd pdo_mysql pdo_pgsql mysqli pgsql igbinary msgpack redis sockets mbstring amqp rdkafka; do
  [ -f "$D/$e.so" ] && ! "$PHP" -n -m 2>/dev/null | grep -qix "$e" && EXT="$EXT -d extension=$D/$e.so"
done
export PP_REDIS_PORT=6379 PP_AMQP_HOST=127.0.0.1 PP_KAFKA_BROKERS=localhost:9092 PP_MYSQL_HOST=127.0.0.1 PP_PGSQL_HOST=127.0.0.1
rc=0
for mode in "" "-d php_prometheus.function_hook=execute"; do
  NO_INTERACTION=1 REPORT_EXIT_STATUS=1 TEST_PHP_EXECUTABLE=$(command -v "$PHP") TEST_PHP_ARGS="$EXT $mode" \
    make test TESTS="-q --show-diff tests/" || rc=1
done
exit $rc
