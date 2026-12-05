#!/bin/bash
# FrankenPHP integration test: threads of one process add into one view, in
# classic and worker mode, and the listener exits with FrankenPHP.
# usage: frankenphp.sh <frankenphp binary> <php_prometheus.so built for its PHP> [port]
set -euo pipefail
FP=$(realpath "$1"); SO=$(realpath "$2"); PORT=${3:-19980}; HTTP=$((PORT + 1))
cd "$(dirname "$0")"; HERE=$PWD
DIR=$(mktemp -d); PID=""
trap '[ -n "$PID" ] && kill $PID 2>/dev/null; rm -rf $DIR' EXIT
cp "$HERE/app.php" "$HERE/frankenphp-worker.php" "$DIR/"
fail() { echo "FAIL: $*"; exit 1; }
value() { curl -sf --max-time 5 "http://127.0.0.1:$PORT/metrics" | awk -v k="$1" 'index($0, k" ") == 1 { print $2; exit }'; }
run() { # mode: classic | worker; flush_interval
  # classic mode adds each thread's held counts at request end. A worker-mode
  # thread never ends its request (FrankenPHP doesn't run RSHUTDOWN between
  # worker requests): it adds them at its first call after the interval, so
  # with flush_interval on, worker mode checks that later requests bring the
  # first 100 in
  printf 'extension=%s\nphp_prometheus.enable=1\nphp_prometheus.function_metrics=1\nphp_prometheus.listen=127.0.0.1:%s\nphp_prometheus.mode=inclusive\nphp_prometheus.flush_interval=%s\n' \
    "$SO" "$PORT" "$2" > "$DIR/pp.ini"
  local args=(php-server --root "$DIR" --listen "127.0.0.1:$HTTP")
  [ "$1" = worker ] && args+=(--worker "$DIR/frankenphp-worker.php")
  PHP_INI_SCAN_DIR=$DIR "$FP" "${args[@]}" >"$DIR/fp.log" 2>&1 &
  PID=$!
  local url="http://127.0.0.1:$HTTP/app.php"; [ "$1" = worker ] && url="http://127.0.0.1:$HTTP/frankenphp-worker.php"
  for _ in $(seq 100); do curl -sf -o /dev/null "$url" && break; sleep 0.1; done
  # 9 more requests, 10 at a time in parallel across FrankenPHP's threads
  local pids=()
  for _ in $(seq 9); do curl -sf -o /dev/null "$url" & pids+=($!); done
  wait "${pids[@]}"
  for _ in $(seq 90); do curl -sf -o /dev/null "$url"; done
  local calls=""
  if [ "$1" = worker ] && [ "$2" != 0 ]; then
    # a thread adds its held counts at its first call after the interval,
    # then not again for an interval: spread the requests over seconds
    sleep 1.2
    for _ in $(seq 80); do
      curl -sf -o /dev/null "$url"
      calls=$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')
      [ "${calls:-0}" -ge 100 ] && break
      sleep 0.25
    done
    [ "${calls:-0}" -ge 100 ] || fail "$1 mode, flush_interval=$2: handle calls = ${calls:-none}, want 100 or more"
    calls=100
  fi
  for _ in $(seq 50); do
    [ "$calls" = 100 ] && break
    calls=$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')
    [ "$calls" = 100 ] && break; sleep 0.1
  done
  [ "$calls" = 100 ] || fail "$1 mode: handle calls = ${calls:-none}, want 100 ($(tail -3 $DIR/fp.log))"
  local w; w=$(value php_prometheus_workers)
  [ "$w" = 1 ] || fail "$1 mode: workers = ${w:-none}, want 1 (threads share one process); $(tail -3 $DIR/fp.log)"
  kill $PID; wait $PID 2>/dev/null || true; PID=""
  for _ in $(seq 50); do curl -sf -o /dev/null "http://127.0.0.1:$PORT/metrics" || break; sleep 0.1; done
  curl -sf -o /dev/null "http://127.0.0.1:$PORT/metrics" && fail "$1 mode: listener still serving after FrankenPHP stopped"
  echo "ok $1 mode (flush_interval=$2)"
}
run classic 1000
run worker 0
run worker 1000
echo PASS
