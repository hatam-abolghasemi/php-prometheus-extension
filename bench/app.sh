#!/bin/bash
# Added time per request-shaped iteration (bench/app/app.php): the default
# settings against functions=all with 0.0.4's defaults.
# usage: bench/app.sh <php binary> <php_prometheus.so> [iterations] [runs]
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-300000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.listen="

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # args: extra php flags
  # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n ${PHP_ARGS:-} "$@" "$HERE/app/app.php" "$N"; done \
    | sed -E 's/.*"ns_per_iter":([0-9.]+).*/\1/' | median
}

echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $N iterations, median of $RUNS runs${PHP_ARGS:+, $PHP_ARGS}"
echo
echo "| configuration | ns per iteration | added ns |"
echo "|---|---:|---:|"
base=$(measure)
row() { local ns; ns=$(measure "${@:2}"); awk -v n="$1" -v a="$ns" -v b="$base" 'BEGIN {printf "| %s | %.0f | %+.0f |\n", n, a, a - b}'; }
printf '| baseline (no extension) | %.0f | +0 |\n' "$base"
# shellcheck disable=SC2086
row "default: self, functions=app, memory + sizes" $EXT
# shellcheck disable=SC2086
row "functions=all, leaf, no collectors (0.0.4 default)" $EXT -d php_prometheus.functions=all -d php_prometheus.mode=leaf \
  -d php_prometheus.collect_memory=0 -d php_prometheus.collect_sizes=0
