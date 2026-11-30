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

## Results for 0.0.1

Measured on a 2-CPU x86_64 VM (TSC clocksource), PHP 8.3.6 NTS.

Without opcache:

| configuration | ns per call | added ns per call | calls/s | RSS (KiB) |
|---|---:|---:|---:|---:|
| baseline (no extension) | 12.7 | +0.0 | 78,963,347 | 15,948 |
| loaded, enable=0 | 11.6 | -1.1 | 85,864,595 | 16,004 |
| leaf (default) | 86.1 | +73.4 | 11,619,865 | 16,244 |
| self | 91.8 | +79.1 | 10,890,234 | 16,360 |
| inclusive | 89.7 | +77.0 | 11,152,449 | 16,280 |
| leaf, sample_rate=10 | 36.5 | +23.8 | 27,364,213 | 16,220 |
| leaf + collect_cpu | 433.2 | +420.5 | 2,308,613 | 16,296 |
| leaf + collect_memory | 93.8 | +81.1 | 10,658,891 | 16,204 |
| leaf + collect_sizes | 93.7 | +81.0 | 10,673,986 | 16,272 |
| inclusive + all collectors | 452.7 | +440.0 | 2,208,734 | 16,216 |

With opcache and the tracing JIT, the extension adds the same per call
(78.3 ns in leaf mode); the JIT only makes the baseline faster (5.4 ns).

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
  lookup and four relaxed atomic adds); 5% is building the function's cache
  key; 5% the begin handler; the rest is the engine's own observer
  bookkeeping. The clock is the floor: reading the CPU's timestamp counter
  directly could halve it, but needs calibration and per-machine checks. That
  is left for a later version, if measurements on real hardware call for it.
- **`collect_cpu` costs about 350 ns more per sampled call**, because the
  thread CPU clock is not in the vDSO: two real syscalls. Use it with
  `sample_rate`.
- **`collect_memory` and `collect_sizes` cost about 8 ns each.**
- **Memory**: about 300 KiB of RSS for one process (the per-thread call stack
  and name cache), plus the 528 KiB shared block, which is shared by every
  worker.
- **`enable=0` costs nothing**: no hook is registered, so the engine runs its
  normal, non-observer code paths.

Contention is not in this benchmark: it runs one process. With many workers
calling the same hot function, the atomic adds on that function's cache line
cost more; see section 5 of [docs/design.md](../docs/design.md).
