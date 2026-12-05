#!/bin/bash
# Swoole integration test: coroutine call chains and multi-worker aggregation.
# usage: swoole.sh <swoole.so> <php_prometheus.so> [php]
set -euo pipefail
SW=$(realpath "$1"); SO=$(realpath "$2"); PHP=${3:-php}
cd "$(dirname "$0")"
# flush_interval=0: these check exact counts right after the work, and a
# long-running worker holds its counts until its next call with it on
EXT="-n -d extension=$SW -d swoole.enable_fiber_mock=1 -d extension=$SO -d php_prometheus.enable=1 -d php_prometheus.function_metrics=1 -d php_prometheus.flush_interval=0"
fail() { echo "FAIL: $*"; exit 1; }

for mode in self inclusive; do
  echo "== coroutines, $mode mode"
  $PHP $EXT -d php_prometheus.listen=127.0.0.1:19960 -d php_prometheus.mode=$mode swoole-coroutines.php 19960 $mode \
    || fail "coroutines in $mode mode"
done

echo "== coroutines without swoole.enable_fiber_mock: auto picks the execute hook and warns"
out=$($PHP -n -d extension=$SW -d extension=$SO -d php_prometheus.enable=1 -d php_prometheus.function_metrics=1 -d php_prometheus.flush_interval=0 -d display_startup_errors=1 \
  -d php_prometheus.listen=127.0.0.1:19964 -d php_prometheus.mode=self swoole-coroutines.php 19964 self 2>&1) \
  || fail "coroutines without fiber_mock: $out"
echo "$out" | grep -q "using function_hook = execute" || fail "no warning without fiber_mock: $out"
echo ok

echo "== coroutine connects"
$PHP $EXT -d php_prometheus.listen=127.0.0.1:19963 swoole-connect.php 19963 || fail "coroutine connects"

echo "== http server, 2 workers"
$PHP $EXT -d php_prometheus.listen=127.0.0.1:19961 -d php_prometheus.mode=inclusive swoole-server.php 19962 &
SERVER=$!; trap 'kill $SERVER 2>/dev/null || true' EXIT
for _ in $(seq 100); do curl -sf -o /dev/null http://127.0.0.1:19962/ && break; sleep 0.1; done
for _ in $(seq 199); do curl -sf -o /dev/null http://127.0.0.1:19962/; done
m=$(curl -sf http://127.0.0.1:19961/metrics)
calls=$(echo "$m" | awk 'index($0, "php_function_calls_total{name=\"handle\",category=\"other\",status=\"ok\"} ") == 1 { print $2 }')
workers=$(echo "$m" | awk '$1 == "php_prometheus_workers" { print $2 }')
[ "$calls" = 200 ] || fail "handle calls = $calls, want 200"
[ "$workers" -ge 2 ] || fail "workers = $workers, want at least 2"
echo "ok handle=$calls workers=$workers"
kill $SERVER; wait $SERVER 2>/dev/null || true
for _ in $(seq 50); do curl -sf -o /dev/null http://127.0.0.1:19961/metrics || break; sleep 0.1; done
curl -sf -o /dev/null http://127.0.0.1:19961/metrics && fail "listener still serving after the server stopped"
echo PASS
