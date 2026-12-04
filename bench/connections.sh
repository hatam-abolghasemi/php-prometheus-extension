#!/bin/bash
# Cost of the connection hooks per connect: N local socket connects
# (bench/connect.php) with connections off and on (the default).
# usage: bench/connections.sh <php binary> <php_prometheus.so> [connects] [runs]
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-20000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.listen="

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n ${PHP_ARGS:-} "$@" "$HERE/connect.php" "$N"; done | sed -E 's/.*"connect_ns":([0-9]+).*/\1/' | median
}

declare -a NAMES=("baseline (no extension)" "default, connections=0" "default (connections=1)")
declare -a FLAGS=("" "$EXT -d php_prometheus.connections=0" "$EXT")

echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $(nproc) CPUs, $N local connects, median of $RUNS runs${PHP_ARGS:+, $PHP_ARGS}"
echo
echo "| configuration | ns per connect | added ns per connect |"
echo "|---|---:|---:|"
base=""
for i in "${!NAMES[@]}"; do
  # shellcheck disable=SC2086
  ns=$(measure ${FLAGS[$i]})
  per=$(awk -v a="$ns" -v n="$N" 'BEGIN {printf "%.0f", a / n}')
  [ -z "$base" ] && base=$per
  echo "| ${NAMES[$i]} | $per | $(awk -v p="$per" -v b="$base" 'BEGIN {printf "%+.0f", p - b}') |"
done
