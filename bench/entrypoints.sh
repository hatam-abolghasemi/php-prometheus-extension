#!/bin/bash
# Cost of an entrypoint per request: a dispatcher calls a controller that
# makes 10 calls (bench/entrypoint.php), with and without entrypoints and
# their CPU time. usage: bench/entrypoints.sh <php binary> <php_prometheus.so> [iterations] [runs]
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-200000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.listen="
EP="$EXT -d php_prometheus.entrypoint_callers=Kernel::handleRaw"

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n ${PHP_ARGS:-} "$@" "$HERE/entrypoint.php" "$N"; done | sed -E 's/.*"ns":([0-9]+).*/\1/' | median
}

declare -a NAMES=("default, no entrypoints" "entrypoints, entrypoint_cpu=0" "entrypoints, entrypoint_cpu=1 (the default)")
declare -a FLAGS=("$EXT" "$EP -d php_prometheus.entrypoint_cpu=0" "$EP")

echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $(nproc) CPUs, $N requests of 1 entrypoint + 11 calls, median of $RUNS runs${PHP_ARGS:+, $PHP_ARGS}"
echo
echo "| configuration | ns per request | added ns per request |"
echo "|---|---:|---:|"
base=""
for i in "${!NAMES[@]}"; do
  # shellcheck disable=SC2086
  ns=$(measure ${FLAGS[$i]})
  per=$(awk -v a="$ns" -v n="$N" 'BEGIN {printf "%.0f", a / n}')
  [ -z "$base" ] && base=$per
  echo "| ${NAMES[$i]} | $per | $(awk -v p="$per" -v b="$base" 'BEGIN {printf "%+.0f", p - b}') |"
done
