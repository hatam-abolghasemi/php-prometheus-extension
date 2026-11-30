# Changelog

## 0.0.1

First release: function-level Prometheus metrics for any PHP application,
whatever its framework or process manager, from one `.so` and no code change.

### Added

- **Every function call observed** through PHP's Observer API (8.2+), plus a
  `zend_execute_internal` hook for built-in functions on PHP 8.1, whose
  observer can't see them. One hook per function type, so nothing is counted
  twice. `zend_execute_ex` is not touched: the JIT keeps working, and there is
  no load-order requirement with Xdebug, Tideways, New Relic or Datadog.
- `php_function_calls_total{name,status}`, `status` = `ok`, `exception` or
  `abort` (`exit()`, a fatal error or a timeout ended the call), and
  `php_function_duration_seconds{name}`, a histogram with
  `php_prometheus.buckets` (default 50 µs to 1 s).
  `php_function_last_duration_seconds{name}`: the most recent sampled call,
  from any worker.
- **Three modes**, `php_prometheus.mode`: `leaf` (default; only calls that
  called no observed function: where time is actually spent), `self` (every
  call, minus its observed children: which of your functions to blame) and
  `inclusive` (every call, full time).
- **Optional collectors**, off by default: `collect_cpu` (thread CPU time,
  two syscalls per sampled call), `collect_memory` (`memory_peak_bytes_total`:
  the highest PHP heap usage seen at function boundaries during a call, minus
  usage at its start; `memory_retained_bytes_total`: usage at the end minus at
  the start, 0 when negative), `collect_sizes` (first 16 arguments' and the
  return value's shallow size). Averages per call come from dividing by
  `php_function_calls_total` in PromQL.
- **Categories**: `php_category_calls_total{category}` and
  `php_category_duration_seconds{category}`. Built-in rules match PHP
  extension APIs only (`db`, `cache`, `http`, `net`, `fs`, `regex`, `json`,
  `serialize`, `crypto`, `compress`, `sleep`, `other`), never framework
  classes; `php_prometheus.categories` adds your own, checked first. They cost
  nothing per call: the listener sums function slots by category at scrape
  time.
- **Runtime**: `php_errors_total{level}` (errors raised, counted before
  `error_reporting`, `@` and error handlers apply), `php_gc_runs_total`,
  `php_gc_collected_total`, `php_autoload_calls_total`,
  `php_autoload_seconds_total`.
- **About the extension**: `php_prometheus_functions_tracked`,
  `php_prometheus_max_functions`, `php_prometheus_overflow_calls_total`,
  `php_prometheus_sampled_calls_total`, `php_prometheus_untimed_calls_total`,
  `php_prometheus_workers` (processes that ran code and are still alive),
  `php_prometheus_scrape_duration_seconds`, `php_prometheus_shm_bytes`,
  `php_prometheus_info{version,php_version,mode}`.
- **One view across workers**: an anonymous shared mapping made at startup,
  inherited by forked workers and shared by threads; counters are relaxed
  atomic adds. A function's slot is claimed lock-free at its first recorded
  call, so a worker killed mid-claim blocks nobody, and `leaf` mode never
  spends slots on functions that are never leaves. 528 KiB at the default
  `php_prometheus.max_functions` of 1024; functions beyond it, or outside
  `php_prometheus.include`, are counted under `name="other"`.
- **Coroutine-safe call tracking**: open calls are matched by their frame,
  and a call's parent is found through the frame's own caller chain, so
  interleaved Fibers and coroutines keep their call chains apart. Under
  Swoole, set `swoole.enable_fiber_mock = On`: without it Swoole doesn't tell
  the engine about coroutine switches, which breaks every extension using the
  Observer API.
- **The listener**: a separate process forked (twice, so no process manager
  sees it as its child) when PHP starts, serving `GET /metrics` and
  `GET /healthz` from a `poll()` loop with raw syscalls only. It never runs
  PHP code, never blocks a request, exits when the last PHP process of its
  group is gone, and waits for the port after an fpm reload.
  `php_prometheus.listen` (default `127.0.0.1:9970`, port ranges for
  one-process-per-worker runtimes), `php_prometheus.auth_token_file` (a bearer
  token read from a file, so it can't leak through `phpinfo()`), and
  `php_prometheus.user` (default `nobody`): it never runs as root.
- **Bounded by design**: `php_prometheus.exclude` (default: `strlen`, `count`,
  `is_*` and other tiny built-ins) stops observation entirely;
  `php_prometheus.sample_rate` times 1 call in N while counting every call;
  `php_prometheus.max_stack` (default 512) bounds open calls per thread.
- About 75 ns added per observed call in the default configuration, 24 ns with
  `sample_rate=10` ([bench/README.md](bench/README.md)).
- Tests: 19 `.phpt` tests, plus integration tests under real php-fpm (workers,
  reload, daemonize, stop), Swoole (coroutines, worker processes) and
  FrankenPHP (classic and worker mode). CI runs them on PHP 8.1 to 8.6, NTS
  and ZTS, without opcache, with opcache and with the tracing JIT, and under
  AddressSanitizer and UndefinedBehaviorSanitizer.
- Releases attach a prebuilt `.so` for every PHP minor × NTS/ZTS ×
  glibc/musl × amd64/arm64, built and tested in the official PHP images.
