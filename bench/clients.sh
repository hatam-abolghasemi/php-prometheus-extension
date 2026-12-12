#!/bin/bash
# Cost of the client operation hooks per operation: N SQLite queries through
# PDO and N commands through a Predis stand-in (bench/client.php), with
# queries off and on.
# usage: bench/clients.sh <php binary> <php_prometheus.so> [operations] [runs]
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-100000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
D=$("$PHP" -r 'echo ini_get("extension_dir");')
PDO="-d extension=$D/pdo.so -d extension=$D/pdo_sqlite.so"
"$PHP" -n $PDO -m 2>/dev/null | grep -qx pdo_sqlite || PDO=""
EXT="-d extension=$SO -d php_prometheus.enable=1 -d php_prometheus.listen="

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # args: field, extra php flags
  local f=$1; shift
  # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n $PDO ${PHP_ARGS:-} "$@" "$HERE/client.php" "$N"; done \
    | sed -E "s/.*\"${f}_ns\":([0-9]+).*/\1/" | median
}

declare -a NAMES=("baseline (no extension)" "default, queries=0" "queries=1" "queries=1, query_fingerprint=1" "type=api (top 10)")
declare -a FLAGS=("" "$EXT" "$EXT -d php_prometheus.queries=1" "$EXT -d php_prometheus.queries=1 -d php_prometheus.query_fingerprint=1" "$EXT -d php_prometheus.type=api")

echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $(nproc) CPUs, $N operations of each kind, median of $RUNS runs${PHP_ARGS:+, $PHP_ARGS}"
echo
echo "| configuration | ns per PDO query | added | ns per Predis command | added |"
echo "|---|---:|---:|---:|---:|"
bs=""; bp=""
for i in "${!NAMES[@]}"; do
  # shellcheck disable=SC2086
  s=$(measure sql ${FLAGS[$i]}); p=$(measure predis ${FLAGS[$i]})
  s=$(awk -v a="$s" -v n="$N" 'BEGIN {printf "%.0f", a / n}'); p=$(awk -v a="$p" -v n="$N" 'BEGIN {printf "%.0f", a / n}')
  [ -z "$bs" ] && bs=$s && bp=$p
  echo "| ${NAMES[$i]} | $s | $(awk -v x="$s" -v b="$bs" 'BEGIN {printf "%+.0f", x - b}') | $p | $(awk -v x="$p" -v b="$bp" 'BEGIN {printf "%+.0f", x - b}') |"
done
