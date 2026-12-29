#!/bin/bash
# php-fpm integration test: requests through several workers add into one view,
# the listener survives daemonizing, follows a reload and exits with fpm.
# usage: fpm.sh <php-fpm binary> <php_prometheus.so> [port]   (CLIENT_PHP: php CLI for the FastCGI client;
#        PP_INI: extra -d flags for the workers, e.g. "-d php_prometheus.flush_interval=0")
set -euo pipefail
FPM=$1; SO=$(realpath "$2"); PORT=${3:-19900}
cd "$(dirname "$0")"; HERE=$PWD
DIR=$(mktemp -d); trap 'kill -QUIT $(cat $DIR/fpm.pid 2>/dev/null) 2>/dev/null || true; rm -rf $DIR' EXIT
cp "$HERE/app.php" "$HERE/bailout.php" "$HERE/bailout-attribute.php" "$HERE/crash.php" "$DIR/"; chmod 755 "$DIR"; chmod 644 "$DIR"/*.php
fail() { echo "FAIL: $*"; exit 1; }
scrape() { curl -sf --max-time 5 "http://127.0.0.1:$PORT/metrics"; }
value() { scrape | awk -v k="$1" 'index($0, k" ") == 1 && !n++ { print $2 }'; } # reads to the end: curl fails on a closed pipe
wait_port() { for _ in $(seq 100); do scrape >/dev/null 2>&1 && return 0; sleep 0.1; done; return 1; }
# listener processes, not counting exited ones not yet reaped by init
listeners() { ps -C php-prometheus -o stat= 2>/dev/null | grep -vc '^Z' || true; }
wait_closed() { for _ in $(seq 100); do scrape >/dev/null 2>&1 || return 0; sleep 0.1; done; return 1; }
requests() { "${CLIENT_PHP:-php}" -n "$HERE/fcgi.php" "$DIR/fpm.sock" "$DIR/${2:-app.php}" "$1" >/dev/null; }
signals() { grep -c "exited on signal" "$DIR/fpm.log" || true; }
# the extension's error lines: on standard error, which is fpm's error_log after a reload
lines() { cat "$DIR/stderr" "$DIR/fpm.log" | grep 'php_prometheus .*: error: ' || true; }
start() {
  cat > "$DIR/fpm.conf" <<CONF
[global]
pid = $DIR/fpm.pid
error_log = $DIR/fpm.log
daemonize = $1
[www]
user = nobody
group = nogroup
listen = $DIR/fpm.sock
listen.mode = 0666
pm = static
pm.max_children = 4
CONF
  "$FPM" -n -R -y "$DIR/fpm.conf" -d extension="$SO" -d php_prometheus.enable=1 -d php_prometheus.function_metrics=1 -d php_prometheus.listen=127.0.0.1:$PORT \
    -d php_prometheus.mode=inclusive -d php_prometheus.app_categories=db,cache,http,net,fs,proc,sleep,json \
    -d php_prometheus.app_constructors=1 -d memory_limit=32M ${PP_INI:-} 2>"$DIR/stderr" &
  for _ in $(seq 100); do [ -S "$DIR/fpm.sock" ] && [ -s "$DIR/fpm.pid" ] && break; sleep 0.1; done
  wait_port || fail "listener did not come up"
}

echo "== foreground master, 4 workers"
start no
requests 200
[ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = 200 ] || fail "handle calls != 200"
[ "$(value 'php_function_calls_total{name="work",category="other",status="ok"}')" = 200 ] || fail "work calls != 200"
[ "$(value 'php_category_calls_total{category="json"}')" = 200 ] || fail "json category != 200"
w=$(value php_prometheus_workers); [ "$w" -ge 2 ] && [ "$w" -le 4 ] || fail "workers = $w, want 2..4 (workers that served requests)"
scrape | grep -q '^php_prometheus_info{.*process_manager="php-fpm"' || fail "process_manager is not php-fpm"
pgrep -x php-prometheus >/dev/null || fail "no listener process"
[ "$(ps -o user= -p "$(pgrep -x php-prometheus | head -1)")" = nobody ] || fail "listener is not running as nobody"
echo ok

echo "== reload (SIGUSR2): new group, counters start again"
kill -USR2 "$(cat $DIR/fpm.pid)"; sleep 1
wait_port || fail "no listener after reload"
for _ in $(seq 50); do [ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = "" ] && break; sleep 0.1; done
requests 10
for _ in $(seq 50); do [ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = 10 ] && break; sleep 0.1; done
[ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = 10 ] || fail "after reload handle calls != 10"
for _ in $(seq 50); do [ "$(listeners)" = 1 ] && break; sleep 0.1; done
[ "$(listeners)" = 1 ] || fail "old listener still running after reload"
echo ok

echo "== bailouts: memory_limit, exit() and an attribute constructor, then the same workers serve"
before=$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')
for kind in memory exit attribute; do
  for _ in 1 2 3 4; do "${CLIENT_PHP:-php}" -n "$HERE/fcgi.php" "$DIR/fpm.sock" "$DIR/bailout.php" 1 "kind=$kind" >/dev/null || true; done
done
requests 8
[ "$(signals)" = 0 ] || fail "a worker died on a signal: $(grep 'exited on signal' "$DIR/fpm.log" | head -1)"
[ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = $((before + 8)) ] || fail "handle calls after the bailouts != $((before + 8))"
[ "$(value 'php_function_calls_total{name="hog",category="other",status="abort"}')" -ge 4 ] || fail "hog not counted as abort"
echo ok

echo "== crashes: __call doesn't, a real one leaves one line, repeats a count"
requests 8 crash.php
[ "$(signals)" = 0 ] || fail "a worker died calling through __call"
for _ in 1 2 3; do "${CLIENT_PHP:-php}" -n "$HERE/fcgi.php" "$DIR/fpm.sock" "$DIR/crash.php" 1 "kind=crash" >/dev/null 2>&1 || true; done
for _ in $(seq 50); do [ "$(signals)" = 3 ] && lines | grep -q crashed && break; sleep 0.1; done
[ "$(signals)" = 3 ] || fail "$(signals) workers died on a signal, want 3"
[ "$(lines | wc -l)" = 1 ] || fail "want 1 line for 3 crashes: $(lines)"
grep -q 'crashed: SIGSEGV in or after .*Crash::now\|crashed: SIGSEGV in or after posix_kill\|crashed: SIGSEGV in or after usleep' <(lines) || fail "the line doesn't name the call: $(lines)"
echo ok

echo "== stop: the listener exits with the group"
kill -QUIT "$(cat $DIR/fpm.pid)"
wait_closed || fail "listener still serving after fpm stopped"
for _ in $(seq 50); do [ "$(listeners)" = 0 ] && break; sleep 0.1; done
[ "$(listeners)" = 0 ] || fail "listener process left behind"
grep -q ': error: 2 more of this crash: SIGSEGV' <(lines) || fail "no count of the repeats: $(lines)"
echo ok

echo "== daemonize = yes"
rm -f "$DIR/fpm.sock" "$DIR/fpm.pid"
start yes
requests 20
[ "$(value 'php_function_calls_total{name="handle",category="other",status="ok"}')" = 20 ] || fail "daemonized handle calls != 20"
kill -QUIT "$(cat $DIR/fpm.pid)"; wait_closed || fail "listener survived daemonized fpm"
echo ok
echo PASS
