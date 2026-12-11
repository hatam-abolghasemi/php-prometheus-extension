#!/usr/bin/env bash
# What the extension costs in memory, per php-fpm worker and shared.
#
# usage: bench/memory.sh <php-fpm binary> <php_prometheus.so> [functions] [requests]
#   PP_INI: extra -d flags for the workers, e.g. "-d php_prometheus.type=api"
#   PHP:    the php CLI for the FastCGI client (default: php)
#
# Starts php-fpm with 4 workers twice, with the extension on and with it off
# (enable=0), on an app that calls [functions] distinct functions (default
# 2000) per request inside one entrypoint, sends [requests] requests (default
# 400) and reads each worker's /proc/<pid>/smaps_rollup. Private_Dirty is the
# memory a worker owns; the difference between the two runs is the extension's
# own. The shared block is mapped once per process group: its size is
# php_prometheus_shm_bytes, and only the pages that were written count.
set -euo pipefail
FPM=$1; SO=$(realpath "$2"); FUNCS=${3:-2000}; REQS=${4:-400}
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=$(mktemp -d); trap 'kill -QUIT $(cat $DIR/fpm.pid 2>/dev/null) 2>/dev/null || true; rm -rf $DIR' EXIT
PORT=19990

{
	echo '<?php namespace App;'
	for i in $(seq "$FUNCS"); do echo "function f$i(\$x) { return \$x + $i; }"; done
	echo 'class Handler { public function handle() { $s = 0;'
	for i in $(seq "$FUNCS"); do echo "\$s = f$i(\$s);"; done
	echo 'return $s; } }'
	echo 'echo (new Handler)->handle(), "\n";'
} > "$DIR/app.php"

kib() { awk -v k="$1:" '$1 == k { print $2 }' "/proc/$2/smaps_rollup"; }

run() { # run <enable>: prints "private_kib rss_kib" averaged over the workers
	cat > "$DIR/fpm.conf" <<CONF
[global]
pid = $DIR/fpm.pid
error_log = $DIR/fpm.log
daemonize = yes
[www]
listen = $DIR/fpm.sock
listen.mode = 0666
pm = static
pm.max_children = 4
CONF
	# shellcheck disable=SC2086
	"$FPM" -n -R -y "$DIR/fpm.conf" -d extension="$SO" -d php_prometheus.enable="$1" \
		-d php_prometheus.listen=127.0.0.1:$PORT -d php_prometheus.entrypoint_callers= \
		-d 'php_prometheus.entrypoints=App\Handler::handle' ${PP_INI:-}
	for _ in $(seq 100); do [ -S "$DIR/fpm.sock" ] && break; sleep 0.1; done
	"${PHP:-php}" -n "$HERE/../tests/integration/fcgi.php" "$DIR/fpm.sock" "$DIR/app.php" "$REQS" >/dev/null
	sleep 0.5
	local master; master=$(cat "$DIR/fpm.pid")
	local priv=0 rss=0 n=0
	for pid in $(pgrep -P "$master"); do
		priv=$((priv + $(kib Private_Dirty "$pid"))); rss=$((rss + $(kib Rss "$pid"))); n=$((n + 1))
	done
	if [ "$1" = 1 ]; then
		curl -s "127.0.0.1:$PORT/metrics" | awk '$1 == "php_prometheus_shm_bytes" { print $2 }' > "$DIR/shm"
	fi
	kill -QUIT "$master"; for _ in $(seq 50); do kill -0 "$master" 2>/dev/null || break; sleep 0.1; done
	echo "$((priv / n)) $((rss / n))"
}

read -r off_priv off_rss < <(run 0)
read -r on_priv on_rss < <(run 1)
echo "functions=$FUNCS requests=$REQS ${PP_INI:-}"
printf '%-28s %10s %10s\n' "per worker (KiB)" Private_Dirty Rss
printf '%-28s %10d %10d\n' "extension off (enable=0)" "$off_priv" "$off_rss"
printf '%-28s %10d %10d\n' "extension on" "$on_priv" "$on_rss"
printf '%-28s %10d %10d\n' "the extension's own" "$((on_priv - off_priv))" "$((on_rss - off_rss))"
echo "shared block: $(($(cat "$DIR/shm" 2>/dev/null || echo 0) / 1024)) KiB mapped once per process group (php_prometheus_shm_bytes)"
