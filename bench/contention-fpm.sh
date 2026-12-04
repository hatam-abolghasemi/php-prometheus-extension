#!/bin/bash
# Contention under php-fpm: N static workers, N concurrent clients on one
# CPU-bound endpoint (fpm/endpoint.php: 5,000 calls of one function per
# request). Prints p50 and p99 latency and worker CPU per request for the
# extension off, at the defaults, and with flush_interval on.
# usage: bench/contention-fpm.sh <php-fpm> <php_prometheus.so> [workers] [requests per client]
# The clients run on the same machine: compare rows of one run.
set -euo pipefail
FPM=$1; SO=$(realpath "$2"); N=${3:-$(nproc)}; R=${4:-300}
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=$(mktemp -d); trap 'kill -QUIT $(cat $DIR/fpm.pid 2>/dev/null) 2>/dev/null || true; rm -rf $DIR' EXIT
cp "$HERE/fpm/endpoint.php" "$DIR/"; chmod 755 "$DIR"; chmod 644 "$DIR/endpoint.php"
TICK=$(getconf CLK_TCK)

cpu_ticks() { # utime + stime of the master's children
  local t=0 p
  for p in $(pgrep -P "$(cat "$DIR/fpm.pid")"); do
    t=$((t + $(awk '{print $14 + $15}' "/proc/$p/stat")))
  done
  echo $t
}

row() { # name, extra php flags
  cat > "$DIR/fpm.conf" <<CONF
[global]
pid = $DIR/fpm.pid
error_log = $DIR/fpm.log
daemonize = no
[www]
user = nobody
group = nogroup
listen = $DIR/fpm.sock
listen.mode = 0666
pm = static
pm.max_children = $N
CONF
  rm -f "$DIR/fpm.sock" "$DIR/fpm.pid"
  # shellcheck disable=SC2086
  "$FPM" -n -R -y "$DIR/fpm.conf" $2 &
  for _ in $(seq 100); do [ -S "$DIR/fpm.sock" ] && [ -s "$DIR/fpm.pid" ] && break; sleep 0.1; done
  php -n "$HERE/fpm/load.php" "$DIR/fpm.sock" "$DIR/endpoint.php" 20 >/dev/null  # warm every worker
  local c0; c0=$(cpu_ticks)
  local pids=() i
  for i in $(seq "$N"); do php -n "$HERE/fpm/load.php" "$DIR/fpm.sock" "$DIR/endpoint.php" "$R" > "$DIR/lat.$i" & pids+=($!); done
  wait "${pids[@]}"
  local c1; c1=$(cpu_ticks)
  sort -n "$DIR"/lat.* > "$DIR/all"
  local total; total=$(wc -l < "$DIR/all")
  local p50 p99
  p50=$(awk -v n="$total" 'NR == int(n * 0.50) { printf "%.0f", $1 / 1000 }' "$DIR/all")
  p99=$(awk -v n="$total" 'NR == int(n * 0.99) { printf "%.0f", $1 / 1000 }' "$DIR/all")
  local cpu; cpu=$(awk -v d=$((c1 - c0)) -v t="$TICK" -v n="$total" 'BEGIN { printf "%.0f", d / t * 1e6 / n }')
  echo "| $1 | $p50 | $p99 | $cpu |"
  kill -QUIT "$(cat "$DIR/fpm.pid")"; wait 2>/dev/null || true
  rm -f "$DIR"/lat.*
}

echo "php-fpm $("$FPM" -n -v | head -1 | awk '{print $2}'), $(nproc) CPUs, $N workers, $N clients x $R requests"
echo
echo "| configuration | p50 (µs) | p99 (µs) | worker CPU per request (µs) |"
echo "|---|---:|---:|---:|"
EXT="-d extension=$SO -d php_prometheus.listen="
row "no extension" ""
row "defaults (flush_interval=0)" "$EXT"
row "flush_interval=1000" "$EXT -d php_prometheus.flush_interval=1000"
