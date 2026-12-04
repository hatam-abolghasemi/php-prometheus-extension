#!/bin/bash
# Contention between workers: N forked processes (sharing the extension's
# block, as php-fpm workers do) call the same small function in a loop.
# Prints ns per call (median over the workers, median of <runs> runs) without
# the extension, with flush_interval=0 (an atomic add per counter per call)
# and with flush_interval=1000 (plain adds, flushed once a second).
# usage: bench/contention.sh <php binary> <php_prometheus.so> [iterations] [runs]
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-2000000}; RUNS=${4:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.listen="
median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # workers, extra php flags
  local w=$1; shift
  # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n "$@" "$HERE/contention.php" "$w" "$N"; done \
    | sed -E 's/.*"ns_per_call":([0-9.]+).*/\1/' | median
}
CPUS=$(nproc)
echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $CPUS CPUs, $N calls per worker, median of $RUNS runs"
echo
echo "| workers | no extension | flush_interval=0 | flush_interval=1000 |"
echo "|---:|---:|---:|---:|"
for w in $(printf '%s\n' 1 2 4 "$CPUS" | sort -nu); do
  # shellcheck disable=SC2086
  printf '| %s | %.1f | %.1f | %.1f |\n' "$w" "$(measure "$w")" "$(measure "$w" $EXT)" \
    "$(measure "$w" $EXT -d php_prometheus.flush_interval=1000)"
done
