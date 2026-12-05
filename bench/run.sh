#!/bin/bash
# Overhead of the extension per call, and the cost of each optional collector.
# usage: bench/run.sh <php binary> <php_prometheus.so> [iterations] [runs]
# Prints a markdown table; each row is the median of <runs> runs.
# PHP_ARGS: extra flags for every run, e.g. opcache and JIT settings.
set -euo pipefail
PHP=$1; SO=$(realpath "$2"); N=${3:-1000000}; RUNS=${4:-7}
HERE=$(cd "$(dirname "$0")" && pwd)
EXT="-d extension=$SO -d php_prometheus.enable=1 -d php_prometheus.function_metrics=1 -d php_prometheus.listen="

median() { sort -n | awk '{a[NR]=$1} END {print a[int((NR+1)/2)]}'; }
measure() { # args: extra php flags
  # shellcheck disable=SC2086
  for _ in $(seq "$RUNS"); do "$PHP" -n ${PHP_ARGS:-} "$@" "$HERE/workload.php" "$N"; done
}

# Rows other than the default pin mode, functions and collectors, so they mean
# the same as in earlier versions; LEAF is the 0.0.4 default.
LEAF="$EXT -d php_prometheus.functions=all -d php_prometheus.mode=leaf -d php_prometheus.collect_memory=0 -d php_prometheus.collect_sizes=0"

declare -a NAMES=(
  "baseline (no extension)"
  "loaded, enable=0"
  "default: self, functions=app, memory + sizes"
  "leaf, functions=all, no collectors (0.0.4 default)"
  "self"
  "inclusive"
  "leaf, sample_rate=10"
  "leaf + duration_histogram"
  "leaf + collect_cpu (cpu_min_duration=0.001: fast functions skip the clock)"
  "leaf + collect_cpu, cpu_min_duration=0 (every call, as before 0.4.0)"
  "leaf + collect_memory"
  "leaf + collect_sizes"
  "inclusive + histograms + all collectors"
  "default + entrypoint_callers set, no dispatcher in the workload"
  "default + entrypoint_callers=parent_fn (every user call's caller is a dispatcher)"
)
declare -a FLAGS=(
  ""
  "$EXT -d php_prometheus.enable=0"
  "$EXT"
  "$LEAF"
  "$LEAF -d php_prometheus.mode=self"
  "$LEAF -d php_prometheus.mode=inclusive"
  "$LEAF -d php_prometheus.sample_rate=10"
  "$LEAF -d php_prometheus.duration_histogram=1"
  "$LEAF -d php_prometheus.collect_cpu=1"
  "$LEAF -d php_prometheus.collect_cpu=1 -d php_prometheus.cpu_min_duration=0"
  "$LEAF -d php_prometheus.collect_memory=1"
  "$LEAF -d php_prometheus.collect_sizes=1"
  "$LEAF -d php_prometheus.mode=inclusive -d php_prometheus.duration_histogram=1 -d php_prometheus.category_histogram=1 -d php_prometheus.collect_cpu=1 -d php_prometheus.collect_memory=1 -d php_prometheus.collect_sizes=1"
  "$EXT -d php_prometheus.entrypoint_callers=Nothing::matches"
  "$EXT -d php_prometheus.entrypoint_callers=parent_fn"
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
