# Benchmarks

`run.sh` measures what the extension adds to each function call, and what each
optional collector costs, on a call-heavy workload (`workload.php`: per
iteration, three user function calls and one internal call, all observed).

```bash
bench/run.sh php modules/php_prometheus.so            # 1,000,000 iterations, median of 7 runs
PHP_ARGS="-d zend_extension=opcache -d opcache.enable_cli=1 -d opcache.jit=tracing -d opcache.jit_buffer_size=64M" \
  bench/run.sh php modules/php_prometheus.so
```

The listener is off (`listen=`) so runs don't compete for a port; it does not
touch the hot path either way.

## Results for 0.0.2

Measured on a 2-CPU x86_64 VM (TSC clocksource), PHP 8.3.6 NTS, without
opcache. Runs on this VM vary by about ±10 ns per call; compare rows of one
run, not across runs.

| configuration | ns per call | added ns per call | calls/s | RSS (KiB) |
|---|---:|---:|---:|---:|
| baseline (no extension) | 11.7 | +0.0 | 85,435,931 | 15,716 |
| loaded, enable=0 | 11.6 | -0.1 | 85,956,206 | 15,796 |
| leaf (default) | 88.5 | +76.8 | 11,305,815 | 16,132 |
| self | 108.1 | +96.4 | 9,253,579 | 16,072 |
| inclusive | 94.8 | +83.1 | 10,544,800 | 16,104 |
| leaf, sample_rate=10 | 35.9 | +24.2 | 27,835,898 | 16,012 |
| leaf + duration_histogram | 104.8 | +93.1 | 9,543,156 | 16,100 |
| leaf + collect_cpu | 440.6 | +428.9 | 2,269,419 | 16,028 |
| leaf + collect_memory | 100.3 | +88.6 | 9,972,219 | 16,028 |
| leaf + collect_sizes | 99.5 | +87.8 | 10,050,503 | 16,040 |
| inclusive + histograms + all collectors | 457.0 | +445.3 | 2,188,319 | 16,016 |

With opcache and the tracing JIT (0.0.1, same hot path), the extension adds
the same per call (78.3 ns in leaf mode); the JIT only makes the baseline
faster (5.4 ns).

## Reading the numbers

- **About 75 ns per observed call** in the default configuration. A request's
  added time is its number of observed calls times that: 10,000 calls is about
  0.75 ms. Excluding small helpers you don't care about (`exclude`) removes
  their cost entirely, since excluded functions are not observed at all.
  `sample_rate=10` brings it to about 24 ns (every call is still counted;
  1 in 10 is timed).
- **Where the time goes** (`perf record` on the workload): 47% is the two
  `clock_gettime(CLOCK_MONOTONIC)` reads, which cost 21 ns each on this VM
  through the vDSO; 20% is the end handler (finding the frame, the name-cache
  lookup, three relaxed atomic adds and one store); 5% is building the function's cache
  key; 5% the begin handler; the rest is the engine's own observer
  bookkeeping. The clock is the floor: reading the CPU's timestamp counter
  directly could halve it, but needs calibration and per-machine checks. That
  is left for a later version, if measurements on real hardware call for it.
- **`collect_cpu` costs about 350 ns more per sampled call**, because the
  thread CPU clock is not in the vDSO: two real syscalls. Use it with
  `sample_rate`.
- **`collect_memory` and `collect_sizes` cost about 10 ns each; a histogram
  about 16 ns** (one more atomic add and the bucket search), which is one
  reason it is off by default.
- **Memory**: about 300 KiB of RSS for one process (the per-thread call stack
  and name cache), plus the 528 KiB shared block, which is shared by every
  worker.
- **`enable=0` costs nothing**: no hook is registered, so the engine runs its
  normal, non-observer code paths.

Contention is not in this benchmark: it runs one process. With many workers
calling the same hot function, the atomic adds on that function's cache line
cost more; see section 5 of [docs/design.md](../docs/design.md).
