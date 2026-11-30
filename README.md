<div align="center">

# php-prometheus-extension

**Every function your PHP app calls, as Prometheus metrics. One `.so`, no code change.**

[![CI](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml/badge.svg)](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/hatam-abolghasemi/php-prometheus-extension)](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases/latest)
![PHP](https://img.shields.io/badge/php-8.1%20to%208.6-777BB4?logo=php&logoColor=white)
![NTS and ZTS](https://img.shields.io/badge/NTS%20%26%20ZTS-supported-success)
![License](https://img.shields.io/badge/license-Apache%202.0-blue)

</div>

A PHP extension that exposes metrics about every function your application
calls, in Prometheus format, at `GET /metrics`. Load one `.so`; change nothing
else. It works the same under php-fpm, Apache, CLI workers, Swoole,
RoadRunner and FrankenPHP, whatever the framework.

```
php_function_calls_total{name="PDOStatement::execute",status="ok"} 18234
php_function_duration_seconds_total{name="curl_exec"} 412.83
php_function_duration_seconds{name="PDOStatement::execute"} 0.0031
php_category_duration_seconds_total{category="db"} 1204.5
```

- **Per function**: calls by outcome (`ok`, `exception`, `abort`), total time,
  and the last call's duration as a gauge that disappears once the function
  goes quiet; optionally a histogram, CPU time, memory peak and retained
  memory, and argument and return sizes.
- **Only what's happening**: no series of zeros. An `exception` series appears
  with the first exception, a category with its first call, a gauge only
  while its function is being called. About 3 series per active function.
- **Per category**: `db`, `cache`, `http`, `fs`, `json`, `regex` and more,
  from PHP's own extension APIs; add your own without recompiling.
- **Runtime**: errors by level, garbage collection, autoloading.
- **Small**: about 75 ns added per observed call, or 24 ns with
  `sample_rate=10` (see [bench/](bench/README.md)); no allocation, lock or
  syscall on the hot path; 528 KiB of shared memory at default settings.
- **Never in the way**: metrics are served by a separate process that only
  reads shared memory, so a scrape can't slow a request, and PHP never waits
  for it.

How it works, and why: [docs/design.md](docs/design.md). Why C:
[docs/decisions/0001-language.md](docs/decisions/0001-language.md).

## Requirements

PHP 8.1 to 8.6, NTS or ZTS, on Linux (x86_64 or aarch64) with glibc 2.17 or
newer (any current distribution, back to CentOS 7) or musl (Alpine). macOS
builds for development.

## Install

Prebuilt `.so` files for every PHP minor × NTS/ZTS × glibc/musl × amd64/arm64
are attached to each [release](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases).
Copy the one matching `php -v` into `php-config --extension-dir`, then:

```ini
; /etc/php/8.3/mods-available/php_prometheus.ini (or conf.d/)
extension=php_prometheus.so
```

From source:

```bash
phpize && ./configure --enable-php-prometheus && make && make test && sudo make install
```

In a container, see [Dockerfile.example](Dockerfile.example).

Check it is on:

```bash
php -m | grep php_prometheus
curl -s 127.0.0.1:9970/metrics | head
```

## Settings

All settings are read once at startup (`PHP_INI_SYSTEM`). An invalid value
logs a startup warning naming the setting, and the default is used.

| Setting | Default | |
|---|---|---|
| `php_prometheus.enable` | `1` | `0`: no hook is registered at all, zero cost |
| `php_prometheus.listen` | `127.0.0.1:9970` | IP literal and port, or a port range (`0.0.0.0:9970-9999`, first free port); empty: no listener |
| `php_prometheus.mode` | `leaf` | `leaf`, `self` or `inclusive` (below) |
| `php_prometheus.include` | empty | comma-separated globs; only matching functions get their own series, the rest go to `name="other"` |
| `php_prometheus.exclude` | `strlen,count,sizeof,is_*,...` | comma-separated globs; matching functions are not observed at all |
| `php_prometheus.sample_rate` | `1` | time 1 call in N; every call is still counted |
| `php_prometheus.max_functions` | `1024` | functions with their own series (64 to 16384) |
| `php_prometheus.max_stack` | `512` | open calls tracked per thread (64 to 8192) |
| `php_prometheus.buckets` | `0.00005,...,1` | 1 to 15 increasing histogram bounds, in seconds |
| `php_prometheus.auth_token_file` | empty | file holding a bearer token required on `/metrics` |
| `php_prometheus.user` | `nobody` | user the listener switches to when PHP starts as root |
| `php_prometheus.collect_cpu` | `0` | thread CPU time per call (a syscall twice per sampled call) |
| `php_prometheus.collect_memory` | `0` | memory peak and retained per call |
| `php_prometheus.collect_sizes` | `0` | argument and return value sizes per call |
| `php_prometheus.categories` | empty | extra categories: `queue:AMQPChannel::*,AMQPQueue::*;db:Doctrine\DBAL\*` |
| `php_prometheus.last_duration` | `1` | the last-value gauge `php_function_duration_seconds` |
| `php_prometheus.gauge_expiry` | `15` | seconds without a call after which a function's gauge is left out of scrapes; set it to your scrape interval; `0`: never |
| `php_prometheus.duration_histogram` | `0` | `php_function_duration_seconds_histogram`, for percentiles: 17 series per function |
| `php_prometheus.category_histogram` | `0` | `php_category_duration_seconds_histogram` |
| `php_prometheus.zero_series` | `0` | `1`: also write series whose value is 0 (every status, category and error level) |

Globs use `*` and `?`, case-insensitive, and match the metric's `name`:
`json_decode`, `App\Repo::find`, `{closure}@/srv/app/src/Kernel.php:42`.

The listener binds to `127.0.0.1` by default. To let Prometheus scrape a pod
or container, set `php_prometheus.listen = 0.0.0.0:9970`, and consider
`auth_token_file`.

### Modes

| Mode | Records | Answers |
|---|---|---|
| `leaf` | calls during which no other observed function was called | where time is actually spent: `PDOStatement::execute`, `curl_exec`, `json_decode` |
| `self` | every call; duration minus its observed children | which of your own functions to blame |
| `inclusive` | every call, full duration | how long a whole operation takes; full error rates |

### Short-lived CLI commands

Every PHP process group starts its own listener, which lives as long as the
group. That's what you want for long-running CLI workers (queue consumers,
Swoole servers). For one-shot commands like `composer` or crons it is harmless
(they give up the port if it's taken) but wasteful, so turn it off in the CLI
configuration:

```ini
; /etc/php/8.3/cli/conf.d/99-php_prometheus.ini
php_prometheus.enable = 0
```

or per command: `php -d php_prometheus.enable=0 bin/console cache:clear`.

### Swoole

Set `swoole.enable_fiber_mock = On`. Without it, Swoole doesn't tell the PHP
engine when it switches coroutines, and the engine's Observer API, which this
extension and others like OpenTelemetry use, loses track of open calls:
calls go uncounted and the process can crash at shutdown. With it on, every
mode is exact under interleaved coroutines.

### RoadRunner and other one-process-per-worker runtimes

Each worker is its own process group with its own listener. Give
`listen` a port range (`0.0.0.0:9970-9999`): each worker takes the first free
port, and Prometheus scrapes the range.

## Metrics

| Metric | Type | Labels | Default |
|---|---|---|---|
| `php_function_calls_total` | counter | `name`, `status` | on |
| `php_function_duration_seconds_total` | counter | `name` | on |
| `php_function_duration_seconds` | gauge, last value | `name` | `last_duration`; expires after `gauge_expiry` |
| `php_function_duration_seconds_histogram` | histogram | `name` | `duration_histogram` |
| `php_function_cpu_seconds_total` | counter | `name` | `collect_cpu` |
| `php_function_memory_peak_bytes_total` | counter | `name` | `collect_memory` |
| `php_function_memory_retained_bytes_total` | counter | `name` | `collect_memory` |
| `php_function_input_bytes_total` | counter | `name` | `collect_sizes` |
| `php_function_output_bytes_total` | counter | `name` | `collect_sizes` |
| `php_category_calls_total` | counter | `category` | on |
| `php_category_duration_seconds_total` | counter | `category` | on |
| `php_category_duration_seconds_histogram` | histogram | `category` | `category_histogram` |
| `php_errors_total` | counter | `level` | on |
| `php_gc_runs_total`, `php_gc_collected_total` | counter | | on |
| `php_autoload_calls_total`, `php_autoload_seconds_total` | counter | | on |
| `php_prometheus_*` | | | about the extension itself |

Each metric's `# HELP` line says exactly what it counts. In short:

- `status="abort"` means the call never returned or threw: `exit()`, a fatal
  error or a timeout ended it.
- Gauges by default, like nginx-prometheus-module: a histogram multiplies
  every function by its bucket count (17 series where a gauge is one). The
  last-value gauge is left out of a scrape once its function has had no call
  for `gauge_expiry` seconds. Counters stay, since a counter that comes and
  goes loses increments in `rate()`, but a counter series is written only once
  it is above 0.
- The only per-function label is the function's name. Argument values never
  become labels.
- Memory peak is the highest PHP heap usage seen at function boundaries during
  the call, minus usage at its start. Retained is usage at the end minus at
  the start. Both count PHP-managed memory only. Divide by calls for averages.
- Sizes are shallow: string length, array element count, other types 0.
- `php_errors_total` counts errors raised, before `error_reporting`, `@` and
  error handlers apply.

### Cardinality

At default settings an active function has about 3 series: its `ok` calls,
its total time and its gauge (an idle one, 2). Each outcome that happened adds
one. With 1024 functions that is about 3,000 series; with `zero_series` and
both histograms on it is 21 per function. In a 200-function test scrape the
defaults wrote 632 series (37 KiB) where all of that on wrote 4,803 (326 KiB). Start with the defaults, watch `php_prometheus_functions_tracked`
and `php_prometheus_overflow_calls_total`, then set `include` to the namespaces
you own if `other` grows.

## PromQL starters

Top 10 functions by time consumed:

```promql
topk(10, sum by (name) (rate(php_function_duration_seconds_total[5m])))
```

Average duration per function:

```promql
sum by (name) (rate(php_function_duration_seconds_total[5m]))
  / sum by (name) (rate(php_function_calls_total[5m]))
```

Latest duration of the slowest functions right now:

```promql
topk(10, max by (name) (php_function_duration_seconds))
```

p95 per function (needs `duration_histogram`):

```promql
histogram_quantile(0.95, sum by (name, le) (rate(php_function_duration_seconds_histogram_bucket[5m])))
```

Waiting vs working (needs `collect_cpu`):

```promql
sum by (name) (rate(php_function_duration_seconds_total[5m]))
  - sum by (name) (rate(php_function_cpu_seconds_total[5m]))
```

Error rate per function:

```promql
sum by (name) (rate(php_function_calls_total{status="exception"}[5m]))
  / sum by (name) (rate(php_function_calls_total[5m]))
```

Share of time by category:

```promql
sum by (category) (rate(php_category_duration_seconds_total[5m]))
```

Average memory a call needs while working (needs `collect_memory`):

```promql
sum by (name) (rate(php_function_memory_peak_bytes_total[5m]))
  / sum by (name) (rate(php_function_calls_total[5m]))
```

## Grafana dashboard

[`grafana/php-dashboard.json`](grafana/php-dashboard.json) is a Grafana 13
dashboard (schema v2) with five tabs: Overview, Functions, Categories,
Resources and Runtime. Import it under Dashboards → New → Import.

It filters by `k8s_source_cluster`, `namespace` and `pod`, the labels a
Kubernetes scrape usually adds. Where your scrapes carry no cluster label, the
Cluster filter stays empty and every panel still works. Panels for opt-in
settings (`duration_histogram`, `category_histogram`, `collect_cpu`,
`collect_memory`, `collect_sizes`) say which setting they need when it is off.
Per-call averages assume `sample_rate = 1`.

## Limits worth knowing

- Calls through `__call` and `__callStatic` are seen only as the magic
  method; the engine doesn't report the trampoline.
- A file's top-level code and `eval()`'d code are not functions and are not
  observed; `php_autoload_seconds_total` covers class loading.
- Durations are wall time; a call suspended in a fiber or coroutine keeps its
  clock running.
- Each generator resume is one observation.
- Counters start at 0 when the process group starts (a php-fpm reload or
  restart); `rate()` handles that.
- Opcache removes calls to trivial functions at compile time; those calls
  never happen, so they are not counted.
- With `sample_rate` above 1, the average is `duration_seconds_total` divided
  by `calls_total / sample_rate`.

## Development

```bash
phpize && ./configure --enable-php-prometheus && make CFLAGS="-O2 -Wall -Wextra -Werror"
NO_INTERACTION=1 make test
tests/integration/fpm.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so
bench/run.sh php modules/php_prometheus.so
```

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).
Report vulnerabilities privately, as described in [SECURITY.md](SECURITY.md).

## License

[Apache 2.0](LICENSE)
