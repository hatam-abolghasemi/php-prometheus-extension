#!/bin/bash
# Overhead of the extension per call, and the cost of each optional collector.
# usage: bench/run.sh <php binary> <php_prometheus.so> [iterations] [runs]
# Prints a markdown table; each row is the median of <runs> runs.
# PHP_ARGS: extra flags for every run, e.g. opcache and JIT settings.
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-1000000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.listen="

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # args: extra php flags
  # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n ${PHP_ARGS:-} "$@" "$HERE/workload.php" "$N"; done
}

declare -a NAMES=(
  "baseline (no extension)"
  "loaded, enable=0"
  "leaf (default)"
  "self"
  "inclusive"
  "leaf, sample_rate=10"
  "leaf + duration_histogram"
  "leaf + collect_cpu"
  "leaf + collect_memory"
  "leaf + collect_sizes"
  "inclusive + histograms + all collectors"
)
declare -a FLAGS=(
  ""
  "$EXT -d php_prometheus.enable=0"
  "$EXT"
  "$EXT -d php_prometheus.mode=self"
  "$EXT -d php_prometheus.mode=inclusive"
  "$EXT -d php_prometheus.sample_rate=10"
  "$EXT -d php_prometheus.duration_histogram=1"
  "$EXT -d php_prometheus.collect_cpu=1"
  "$EXT -d php_prometheus.collect_memory=1"
  "$EXT -d php_prometheus.collect_sizes=1"
  "$EXT -d php_prometheus.mode=inclusive -d php_prometheus.duration_histogram=1 -d php_prometheus.category_histogram=1 -d php_prometheus.collect_cpu=1 -d php_prometheus.collect_memory=1 -d php_prometheus.collect_sizes=1"
)

echo "PHP: $("$PHP" -n -r 'echo PHP_VERSION, PHP_ZTS ? " ZTS" : " NTS";'), $(nproc) CPUs, $N iterations x 4 calls, median of $RUNS runs${PHP_ARGS:+, $PHP_ARGS}"
echo
echo "| configuration | ns per call | added ns per call | calls/s | RSS (KiB) |"
echo "|---|---:|---:|---:|---:|"
base=""
for i in "${!NAMES[@]}"; do
  # shellcheck disable=SC2086
  out=$(measure ${FLAGS[$i]})
  ns=$(echo "$out" | sed -E 's/.*"ns":([0-9]+).*/\1/' | median)
  rss=$(echo "$out" | sed -E 's/.*"rss_kb":([0-9]+).*/\1/' | median)
  calls=$((N * 4))
  per=$(awk -v a="$ns" -v c="$calls" 'BEGIN {printf "%.1f", a / c}')
  [ -z "$base" ] && base=$per
  added=$(awk -v p="$per" -v b="$base" 'BEGIN {printf "%+.1f", p - b}')
  cps=$(awk -v a="$ns" -v c="$calls" 'BEGIN {printf "%.0f", c / (a / 1e9)}')
  echo "| ${NAMES[$i]} | $per | $added | $cps | $rss |"
done
