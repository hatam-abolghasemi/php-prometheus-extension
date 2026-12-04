<div align="center">

# php-prometheus-extension

**Your PHP code's functions, and the database, cache and HTTP calls they make, as Prometheus metrics. One `.so`, no code change.**

[![CI](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml/badge.svg)](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/hatam-abolghasemi/php-prometheus-extension)](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases/latest)
![PHP](https://img.shields.io/badge/php-7.0%20to%207.4%20%7C%208.1%20to%208.6-777BB4?logo=php&logoColor=white)
![NTS and ZTS](https://img.shields.io/badge/NTS%20%26%20ZTS-supported-success)
![License](https://img.shields.io/badge/license-Apache%202.0-blue)

</div>

A PHP extension that exposes metrics about the functions your team wrote, and
the PDO, Redis, curl and other calls they make, in Prometheus format, at
`GET /metrics`. Metrics, not traces: every call adds into counters, nothing is
kept per request. Load one `.so`; change nothing else. It works the same under
php-fpm, Apache, CLI workers, Swoole, RoadRunner and FrankenPHP, whatever the
framework.

```
php_function_calls_total{name="App\\Service\\OrderService::place",status="ok"} 18234
php_function_duration_seconds_total{name="App\\Service\\OrderService::place"} 412.83
php_function_duration_seconds{name="PDOStatement::execute"} 0.0031
php_category_duration_seconds_total{category="db"} 1204.5
```

- **Your code, not the framework's**: by default only functions defined
  outside `vendor/`, plus PHP's database, cache, HTTP, network, file and other
  I/O calls. Library code and small built-ins (`str_*`, `array_*`, …) are not
  observed at all; their time counts in your function that called them.
  `php_prometheus.functions = all` observes everything.
- **Per function**: calls by outcome (`ok`, `exception`, `abort`), total time,
  the last call's duration as a gauge that disappears once the function goes
  quiet, memory peak and retained memory, and argument and return sizes;
  optionally a histogram and CPU time.
- **Only what's happening**: no series of zeros. An `exception` series appears
  with the first exception, a category with its first call, a gauge only
  while its function is being called. About 7 series per active function.
- **Per category**: `db`, `cache`, `http`, `fs` and more, from PHP's own
  extension APIs, on every function series too; add your own without
  recompiling.
- **Connections**: which databases, caches, brokers and HTTP hosts the app
  connects to, how often and how long the connect takes, read from the
  connect call itself (`host:port`, never credentials); for curl, new versus
  reused connections and the time of DNS, TCP, TLS and the server's answer.
- **Runtime**: errors by level, garbage collection, autoloading.
- **Small**: about 100 ns added per observed call, and far fewer calls are
  observed than before: on a request-shaped workload the added time is about
  a seventh of 0.0.4's (see [bench/](bench/README.md)); no allocation, lock or
  syscall on the hot path; 692 KiB of shared memory at default settings.
  Each worker adds up its own counts and adds them to the shared ones at
  request end, so workers on several cores don't slow each other down.
- **Never in the way**: metrics are served by a separate process that reads
  shared memory, so a scrape can't slow a request, and PHP never waits for it.
- **Stable**: since 1.0.0, metric names, labels, settings and defaults
  follow semantic versioning ([Stability](#stability)).
- **Runs for months**: in a long-lived process group, the slot of a function
  idle for an hour is recycled once the table is nearly full, so new
  functions keep getting their own series.

How it works, and why: [docs/design.md](docs/design.md). What it costs, and
how it differs from a profiler: [docs/cost.md](docs/cost.md). Why C:
[docs/decisions/0001-language.md](docs/decisions/0001-language.md).

## Quick start

On a server or VM, install the build that matches your PHP (version, NTS/ZTS,
glibc/musl, CPU) from the latest release and enable it:

```bash
curl -fsSL https://raw.githubusercontent.com/hatam-abolghasemi/php-prometheus-extension/main/install.sh | sudo sh
```

Restart PHP so it loads the extension (the service name depends on your
distribution and PHP version):

```bash
sudo systemctl restart php8.3-fpm
```

Look at the metrics:

```bash
curl -s 127.0.0.1:9970/metrics | grep -E '^php_(function|category)_calls_total' | head
```

In a container image built on an official `php` image, add to the Dockerfile:

```dockerfile
RUN curl -fsSL https://raw.githubusercontent.com/hatam-abolghasemi/php-prometheus-extension/main/install.sh | sh \
 && printf 'php_prometheus.listen = 0.0.0.0:9970\n' > "$PHP_INI_DIR/conf.d/zz-php_prometheus.ini"
EXPOSE 9970
```

Then point Prometheus at port `9970` and import the
[Grafana dashboard](#grafana-dashboard). On Symfony or Laravel, add the
framework's generated code to `exclude_paths` ([below](#what-is-tracked)),
and name its dispatcher in `entrypoint_callers` for per-endpoint metrics
([Entrypoints](#entrypoints)). The defaults are meant to be kept; [Settings](#settings) has the rest.

`install.sh` takes `VERSION=1.0.0` for a given release, `PHP=/usr/bin/php8.2`
for another PHP on the same machine, and `ENABLE=0` to copy the `.so` without
writing an ini file.

## Compatibility

| | Supported | Tested in CI | Notes |
|---|---|---|---|
| PHP | 7.0 to 7.4, and 8.1 to 8.6 (not 8.0) | all, and 8.1.2 | a function that is not observed still costs a few ns per call: about 7 ns on 8.2+ (the engine's own observer check), 11 ns for built-ins on 8.1 (observed through `zend_execute_internal`), 4 to 6 ns on 7.x; PHP 7 and [8.1.0 to 8.1.2](#php-810-to-812) have limits of their own |
| Thread safety | NTS and ZTS | both | |
| OS and libc | Linux with glibc 2.17 or newer (back to CentOS 7), or musl (Alpine) | both | macOS builds for development |
| CPU | x86_64, aarch64 | both | |
| Opcache and JIT | yes | without opcache, with opcache, with the tracing JIT | on 8.x `zend_execute_ex` is replaced only with `function_hook = execute`, the default on [8.1.0 to 8.1.2](#php-810-to-812), and the JIT then turns itself off |
| php-fpm | yes | workers, reload, bailouts (memory limit, `exit()`, an attribute's constructor), daemonize, stop | |
| FrankenPHP | classic and worker mode | both | |
| Swoole | yes | coroutines and worker processes | needs `swoole.enable_fiber_mock = On` ([below](#swoole)) |
| RoadRunner and other one-process-per-worker runtimes | yes | no | give `listen` a port range ([below](#roadrunner-and-other-one-process-per-worker-runtimes)) |
| Apache `mod_php`, CLI workers | yes | CLI only | |
| Frameworks | any: nothing is framework-specific | plain PHP | recipes for Symfony and Laravel under [What is tracked](#what-is-tracked); debug modes are normal input, a container compiled on the first request included |
| Other Observer API extensions (Xdebug, OpenTelemetry, Tideways, New Relic, Datadog) | side by side, any load order | no | |

## Stability

Since 1.0.0 the extension follows [semantic versioning](https://semver.org).
Until 2.0.0, a minor or patch release never breaks a query, a dashboard or an
ini file that worked with an earlier 1.x:

- **Kept:** metric names and types, label names and what their values mean
  (`status`, `category`, `type`, `connection`, `phase`, …), setting names,
  their valid values and their defaults, and what each metric counts as its
  `# HELP` line says.
- **May be added in a minor release:** metrics, labels on new metrics,
  settings (off, or with a default that changes nothing), categories and
  connection types, and series that only appear with a new setting on.
- **Not covered:** `# HELP` wording, the startup line, the order of series in
  a scrape, the shared memory layout (internal: the listener and the workers
  always run the same build), performance numbers, and the Grafana
  dashboard's layout, which follows the metrics but may change in any
  release.

A change outside this needs 2.0.0, and the CHANGELOG lists it under
"Breaking".

## Install

Prebuilt `.so` files for every PHP minor × NTS/ZTS × glibc/musl × amd64/arm64
are attached to each [release](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases),
with `SHA256SUMS`; [`install.sh`](install.sh) picks the right one. By hand,
copy the one matching `php -v` into `php-config --extension-dir`, then:

```ini
; /etc/php/8.3/mods-available/php_prometheus.ini (or conf.d/)
extension=php_prometheus.so
```

From source:

```bash
phpize && ./configure --enable-php-prometheus && make && make test && sudo make install
```

In a container, see also [Dockerfile.example](Dockerfile.example).

Check it is on:

```bash
php -m | grep php_prometheus
curl -s 127.0.0.1:9970/metrics | head
```

## Settings

All settings are read once at startup (`PHP_INI_SYSTEM`). An invalid value
logs a startup warning naming the setting, and the default is used. No
setting is required: with none at all, every default applies.

About 10 seconds after a process group starts, its listener writes one line
with the effective settings to the group's standard error (`docker logs`,
php-fpm's log when it runs in the foreground), marking the ones left at their
default:

```
php_prometheus 1.0.0: PHP 8.1.2, function_hook=execute (auto: PHP 8.1.0 to 8.1.2 crash with observers on attribute instantiation, php-src #81430), listen=127.0.0.1:9970 (default), functions=app (default), mode=self (default), exclude_paths="*/vendor/*" (default), max_functions=1024 (default), max_stack=512 (default), entrypoint_callers="Symfony\Component\HttpKernel\HttpKernel::handleRaw"
```

Commands that only inspect PHP (`php-fpm -m`, `-i`, `-t`, `--ri`) end before
that and print nothing; so do scripts shorter than 10 seconds. With `listen`
empty there is no listener and no line.

| Setting | Default | |
|---|---|---|
| `php_prometheus.enable` | `1` | `0`: the extension is off: no hook is registered at all, zero cost |
| `php_prometheus.function_hook` | `auto` | how calls are seen: `observer` (the Observer API, PHP 8), `execute` (wrapping `zend_execute_ex`, as on PHP 7); `auto`: `observer`, except `execute` on PHP 7 and on [8.1.0 to 8.1.2](#php-810-to-812) |
| `php_prometheus.listen` | `127.0.0.1:9970` | IP literal and port, or a port range (`0.0.0.0:9970-9999`, first free port); empty: no listener |
| `php_prometheus.mode` | `self` | `self`, `leaf` or `inclusive` (below) |
| `php_prometheus.functions` | `app` | `app`: your own functions and the built-ins of `app_categories`; `all`: every function ([below](#what-is-tracked)) |
| `php_prometheus.exclude_paths` | `*/vendor/*` | comma-separated globs on the file a function is defined in; with `functions = app`, functions from matching files are not observed |
| `php_prometheus.app_categories` | `db,cache,http,net,fs,proc,sleep` | with `functions = app`, the categories whose built-ins are observed: where code waits, not where it computes |
| `php_prometheus.app_constructors` | `0` | with `functions = app`, `1` also observes constructors defined in your code |
| `php_prometheus.include` | empty | comma-separated globs; only matching functions get their own series, the rest go to `name="other"`; a match is observed even outside the app's code |
| `php_prometheus.exclude` | `strlen,count,sizeof,is_*,...` | comma-separated globs; matching functions are not observed at all |
| `php_prometheus.sample_rate` | `1` | time 1 call in N; every call is still counted |
| `php_prometheus.max_functions` | `1024` | functions with their own series (64 to 16384) |
| `php_prometheus.max_stack` | `512` | open calls tracked per thread (64 to 8192) |
| `php_prometheus.buckets` | `0.00005,...,1` | 1 to 15 increasing histogram bounds, in seconds |
| `php_prometheus.auth_token_file` | empty | file holding a bearer token required on `/metrics` |
| `php_prometheus.user` | `nobody` | user the listener switches to when PHP starts as root |
| `php_prometheus.collect_cpu` | `0` | thread CPU time per call (two syscalls per measured call), for functions averaging `cpu_min_duration` |
| `php_prometheus.cpu_min_duration` | `0.001` | with `collect_cpu`, the CPU clock is read only for functions whose average timed duration is at least this many seconds; `0`: every timed call |
| `php_prometheus.flush_interval` | `1000` | milliseconds (10 to 60000), or `0`: each worker adds up its counts privately and adds them to the shared counters at each request end and at most this long apart, instead of an atomic add per counter per call; `0`: an atomic add per call, every count visible at once ([below](#many-workers-flush_interval)) |
| `php_prometheus.collect_memory` | `1` | memory peak and retained per call |
| `php_prometheus.collect_sizes` | `1` | argument and return value sizes per call |
| `php_prometheus.categories` | empty | extra categories: `queue:AMQPChannel::*,AMQPQueue::*;db:Doctrine\DBAL\*`; a match is observed even outside the app's code |
| `php_prometheus.last_duration` | `1` | the last-value gauge `php_function_duration_seconds` |
| `php_prometheus.gauge_expiry` | `15` | seconds without a call after which a function's gauge is left out of scrapes; set it to your scrape interval; `0`: never |
| `php_prometheus.slot_idle_expiry` | `3600` | seconds without a call after which a function's slot is recycled, while over 90% of `max_functions` are taken; its counts stay in the category totals; `0`: never |
| `php_prometheus.duration_histogram` | `0` | `php_function_duration_seconds_histogram`, for percentiles: 17 series per function |
| `php_prometheus.category_histogram` | `0` | `php_category_duration_seconds_histogram` |
| `php_prometheus.zero_series` | `0` | `1`: also write series whose value is 0 (every status, category and error level) |
| `php_prometheus.entrypoint_callers` | empty (off) | comma-separated globs on display names: the [dispatchers](#entrypoints) whose callables are entrypoints |
| `php_prometheus.entrypoint_passthrough` | empty | comma-separated globs: frames skipped between a dispatcher and its entrypoint (Laravel's `callAction`) |
| `php_prometheus.entrypoint_cpu` | `1` | thread CPU time per entrypoint call (two syscalls per request); only with `entrypoint_callers` set |
| `php_prometheus.entrypoint_histogram` | `0` | `php_entrypoint_duration_seconds_histogram` |
| `php_prometheus.entrypoint_label_categories` | empty | categories whose functions get an `entrypoint` label, e.g. `db,cache,http`: which endpoint calls the database |
| `php_prometheus.max_entrypoints` | `256` | entrypoints with their own series (16 to 4096), apart from `max_functions` |
| `php_prometheus.connections` | `1` | [connect calls and curl transfers](#connections), by target |
| `php_prometheus.connection_targets` | empty (all) | comma-separated globs on `target`; other targets count as `target="other"` |
| `php_prometheus.max_targets` | `256` | target slots (16 to 4096), apart from `max_functions`; beyond it, `target="other"` |
| `php_prometheus.connection_histogram` | `0` | `php_connection_connect_seconds_histogram` |

Globs use `*` and `?`, case-insensitive. `include`, `exclude` and
`categories` match the metric's `name`: `json_decode`, `App\Repo::find`,
`{closure}@/srv/app/src/Kernel.php:42`; `exclude_paths` matches the full path
of the file a function is defined in.

The listener binds to `127.0.0.1` by default. To let Prometheus scrape a pod
or container, set `php_prometheus.listen = 0.0.0.0:9970`, and consider
`auth_token_file`.

### What is tracked

With the default `functions = app`, a function is observed when it is:

- **yours**: a PHP function, method or closure defined in a file that doesn't
  match `exclude_paths` (default `*/vendor/*`, where Composer installs
  libraries and frameworks), except constructors (`app_constructors = 1`
  observes them too);
- **a built-in where code waits**, in a category listed in `app_categories`:
  `db` (PDO, mysqli, pgsql, MongoDB, …), `cache` (Redis, Memcached, APCu),
  `http` (curl), `net`, `fs`, `proc` (`exec`, `proc_open`, …) and `sleep`,
  Swoole's coroutine clients included. `PDO::__construct`, the database
  connect, is one of them;
- or named by `include` or a `categories` rule, wherever it is defined.

Everything else is not observed at all: library code, small built-ins like
`str_replace`, `array_map` or `dirname`, and built-ins whose categories only
compute (`regex`, `json`, `serialize`, `crypto`, `compress`: `preg_match` is
called thousands of times per request for about a microsecond each). No
handler runs for them, they get no series, and their time counts in the time
of your function that called them. Add a category to `app_categories` to see
its built-ins again; `functions = all` observes every function, as 0.0.4 did.

Frameworks keep generated code outside `vendor/`. Add it to `exclude_paths`:

```ini
; Symfony: the compiled container and proxies
php_prometheus.exclude_paths = */vendor/*,*/var/cache/*
```

```ini
; Laravel: compiled views and cached bootstrap files
php_prometheus.exclude_paths = */vendor/*,*/storage/framework/*,*/bootstrap/cache/*
```

To see one library anyway, give it a category:

```ini
php_prometheus.categories = orm:Doctrine\ORM\*
```

### Entrypoints

Function metrics say which code is slow; entrypoint metrics say which
endpoint, as the application sees it. An entrypoint is a function a
dispatcher calls through a callable, like the controller a framework's kernel
resolved for a request. Its series are always inclusive (everything it called,
whatever `mode` is) and every call is timed: calls by outcome, total time, the
last call's duration, memory peak and CPU time. With the nginx or ingress
latency next to it, `sidecar latency - entrypoint latency` is time spent
before PHP ran the controller: queueing, bootstrap, too few workers.

It is off until you name the dispatchers. Nothing in the extension knows a
framework: these are settings, checked against the frameworks' own source.

```ini
; Symfony 2.8 to 7.4
php_prometheus.entrypoint_callers = "Symfony\Component\HttpKernel\HttpKernel::handleRaw"

; Laravel 5.1 to 12: controllers, and closure routes before and after 9.x
php_prometheus.entrypoint_callers = "Illuminate\Routing\ControllerDispatcher::dispatch,Illuminate\Routing\Route::runCallable,Illuminate\Routing\CallableDispatcher::dispatch"
php_prometheus.entrypoint_passthrough = "*::callAction"
```

How a call is recognized: walking up from the called function, internal
frames (`call_user_func_array`) and `entrypoint_passthrough` frames are
skipped; the first remaining frame must match `entrypoint_callers` and be
calling through a callable decided at runtime (`$controller(...$args)`,
`call_user_func_array()`, `$controller->{$method}()`), or through one of the
skipped frames. That is what tells the controller apart from the dispatcher's
own calls: `handleRaw` also calls `filterResponse()`, constructs events and
calls the event dispatcher, and none of those is an entrypoint.

- A controller outside the app's code (Symfony's `ErrorController`, a
  bundle's controller) is still an entrypoint, without function series of its
  own. With the Observer API it is seen when its first call in a request comes
  from a dispatcher, which is how controllers are called.
- Sub-requests (`forward()`, error rendering) are entrypoints of their own;
  the outer one keeps its inclusive time.
- Octane (Swoole, RoadRunner, FrankenPHP) goes through the same kernel and
  router: the presets work unchanged.
- Closure routes are named `{closure}@<file>:<line>`, one series each.
- Entrypoints have their own `max_entrypoints` table: functions over
  `max_functions` never take their place. Beyond it, `entrypoint="other"`.
- `entrypoint_label_categories = "db,cache,http"` answers "which endpoint is
  hammering the database" without traces: functions of those categories get
  an `entrypoint` label (`""` outside any entrypoint). That is one series per
  pair, in `max_functions`.
- CPU time is the thread's CPU clock, read at the start and end of each
  entrypoint call, inside the wall clock window, so it never exceeds the
  duration and `duration - cpu` (waiting) is never negative. Under
  coroutines (Swoole) every coroutine that ran on the thread in between
  counts too: an upper bound there.
- `entrypoint_callers = "*"` (or any glob of only wildcards) makes every
  function called through a callable an entrypoint: event listeners,
  container factories, autoloaders. The extension warns at startup; use the
  presets above.

Cost: about 8 ns per observed call for the check with `entrypoint_callers`
set, and per request about 0.1 µs per entrypoint plus 0.4 µs for its CPU time
(`bench/`, [cost](docs/cost.md)).

### Connections

Which external targets the app connects to, how often, and how long the
connect takes. On by default (`connections = 0` turns it off). The target is
read from the connect call's own arguments, so it is the name the app asked
for (a DSN host, a Redis host, a URL host) before any DNS resolution:
`host:port`, `unix:<path>`, or `localhost` for a MySQL or PostgreSQL client's
default socket. Never user, password, database, path or query.

| `type` | Connect calls |
|---|---|
| `pdo` | `PDO::__construct`, `PDO::connect` (MySQL, PostgreSQL, SQL Server, dblib; other drivers as `<driver>:`; SQLite is a file, not counted) |
| `mysqli` | `mysqli::__construct`, `mysqli::connect`, `mysqli::real_connect`, `mysqli_connect`, `mysqli_real_connect` |
| `pgsql` | `pg_connect`, `pg_pconnect` |
| `redis` | `Redis::connect`, `open`, `pconnect`, `popen`; `RedisCluster::__construct` (its first seed) |
| `amqp` | `AMQPConnection::connect`, `reconnect`, `pconnect`, `preconnect` |
| `socket` | `stream_socket_client`, `fsockopen`, `pfsockopen`, `socket_connect`: Predis, php-amqplib and other pure-PHP clients |
| `swoole` | `Swoole\Coroutine\Client::connect`, `Swoole\Coroutine\Redis::connect`, `Swoole\Coroutine\MySQL::connect` |
| `http` | each curl transfer: `curl_exec`, and each handle `curl_multi_info_read` returns |

- **Connects**: `php_connections_opened_total` by `type`, `target`,
  `persistent` and `status` (`error`: the call returned false or threw, or a
  timeout ended it), and the connect time. Under php-fpm without persistent
  connections every request reconnects, so this is the connect rate the
  database sees; with persistent connections, Octane or Swoole it should stay
  near 0, and a spike is a reconnect storm. A persistent connect call
  (`pconnect`, `PDO::ATTR_PERSISTENT`) that reuses the process's connection
  counts too, with a connect time near 0.
- **HTTP**: after each transfer, libcurl's own numbers. `php_http_client_requests_total`
  by `connection`: `new` or `reused` (all `new` means keep-alive isn't
  working), and `php_http_client_phase_seconds_total` by `phase`: `dns`, `connect`
  and `tls` on new connections, `ttfb` (request sent to first response byte)
  on all. The target is `scheme://host:port` of the effective URL. A transfer
  that fails to resolve, connect or finish its TLS handshake counts as
  `php_connections_opened_total{type="http",status="error"}`.
- Connect calls are hooked whether or not they are observed as functions:
  `functions = app` or `exclude` don't hide them.
- `max_targets` bounds the series: curl to user-controlled hosts (webhooks)
  can't grow them without limit. Over it, or outside `connection_targets`,
  counts go to `target="other"`; `php_prometheus_targets_overflow_total`
  counts the first case.
- Not seen: `file_get_contents('http://…')` and other stream wrappers, gRPC
  (its C core keeps its own connections), and libraries that connect inside
  their own C code without a PHP call.

Cost: nothing on ordinary calls. About 1 µs per connect, against 12 µs for a
local TCP connect, and one `curl_getinfo()` per transfer (`bench/`,
[cost](docs/cost.md)).

### Modes

| Mode | Records | Answers |
|---|---|---|
| `self` (default) | every call; duration minus its observed children | which of your own functions to blame: its own code and the library code it calls, without the database, cache and HTTP calls it makes |
| `leaf` | calls during which no other observed function was called | where time is actually spent: `PDOStatement::execute`, `curl_exec`, `json_decode` |
| `inclusive` | every call, full duration | how long a whole operation takes; full error rates |

### Short-lived CLI commands

Every PHP process group starts its own listener, which lives as long as the
group. That's what you want for long-running CLI workers (queue consumers,
Swoole servers). For one-shot commands like `composer` or crons it is harmless
(when the port is taken, for example by php-fpm, the listener retries quietly
and warns once only if the command still runs after 30 seconds) but wasteful,
so turn it off in the CLI configuration:

```ini
; /etc/php/8.3/cli/conf.d/99-php_prometheus.ini
php_prometheus.enable = 0
```

or per command: `php -d php_prometheus.enable=0 bin/console cache:clear`.

### PHP 7

PHP 7.0 to 7.4 have no Observer API, so the extension hooks calls the older way,
by wrapping `zend_execute_ex` as Xdebug and Tideways do. Everything works
as on PHP 8, with these differences:

- `php_errors_total` counts the errors that reach PHP's own error handler:
  every fatal error, and others unless a user error handler (most frameworks
  install one) took them. PHP 8 reports every error raised.
- Argument and return sizes count a return value only when the caller uses
  it.
- Calls run one C function deeper each, so very deep recursion reaches the C
  stack limit sooner, as with Xdebug. With another extension that wraps
  `zend_execute_ex`, both work; which one sees a call first depends on load
  order.
- A call that isn't observed still passes through the wrapper: about 4 to
  6 ns, about what the engine's observer check costs on PHP 8.
- Not tested under Swoole (its 4.x versions support PHP 7); FrankenPHP needs
  PHP 8.2 anyway.
- Before 7.2, a closure made by `Closure::fromCallable()` is named like any
  closure, by its file and line, not after the function it wraps.

Anonymous classes get the same `class@anonymous@<file>:<line>` names on every
version (7.0 to 7.3 name them internally after a memory address, which
differs between processes).

The last PHP 7 release, 7.4, has had no security fixes since November 2022. PHP 8.0 is not
supported: the extension has never been built or tested against it, and it
is out of support too.

### PHP 8.1.0 to 8.1.2

These releases crash, with any extension that uses the Observer API, when an
attribute's constructor runs through `ReflectionAttribute::newInstance()`
while another observed call is open: the engine reads a call frame it built
on the C stack ([php-src #81430](https://bugs.php.net/bug.php?id=81430),
fixed in 8.1.3). Symfony and Laravel instantiate attributes when they build
their container, so with a container compiled at runtime (debug mode, or a
cache not warmed at build time) every worker crashed on its first request.

On these releases `function_hook = auto` therefore uses the `execute` backend,
the one PHP 7 uses, with the same [differences](#php-7). One more: opcache's
JIT refuses extensions that replace `zend_execute_ex`, so where the JIT is
configured it turns itself off with a startup warning (it is off by default on
8.1, `opcache.jit_buffer_size = 0`).

Ubuntu 22.04 ships 8.1.2 and backported the fix in `8.1.2-1ubuntu2.15`, which
still reports 8.1.2. On a fixed package, `function_hook = observer` gives the
faster hook back. Updating PHP is the better fix.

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

### Many workers: flush_interval

Every worker adds to the same counters of a function, so under several busy
workers on several cores the counters' cache line moves between cores on each
call: on a 2-CPU VM, two workers calling one small function paid about 400 ns
per call instead of 130, and a php-fpm request making 5,000 such calls took
4 times as long ([bench](bench/README.md#contention-between-workers)).

So by default (`flush_interval = 1000`, since 1.0.0) each worker (each thread under ZTS) adds to a private copy with plain
adds and adds that to the shared counters at each request end, and at most
`flush_interval` ms apart in workers whose requests never end (Swoole,
RoadRunner, FrankenPHP's worker mode, a long CLI script). The cost:

- A scrape sees a long-running worker's counts up to one interval late, and
  an idle long-running worker keeps its last counts until its next call or
  its exit. php-fpm, Apache and classic FrankenPHP add them at every request
  end.
- A worker killed mid-request (SIGKILL, `request_terminate_timeout`) loses the
  counts of that request, or of the interval; with 0 it loses only the open
  call.
- `cpu_min_duration` decides from the shared averages, so it learns one
  flush later.

Where every count must show at once (a long CLI script that scrapes itself, a
test), or for a long-running runtime with little traffic:

```ini
php_prometheus.flush_interval = 0
```

- Memory: a private copy of the slot table per worker, of which only the
  slots it counts in are touched (512 bytes each).

Connects and curl transfers are counted directly either way: one each per
connect is not where contention comes from.

## Metrics

| Metric | Type | Labels | Default |
|---|---|---|---|
| `php_function_calls_total` | counter | `name`, `category`, `status` | on |
| `php_function_duration_seconds_total` | counter | `name`, `category` | on |
| `php_function_duration_seconds` | gauge, last value | `name`, `category` | `last_duration`; expires after `gauge_expiry` |
| `php_function_duration_seconds_histogram` | histogram | `name`, `category` | `duration_histogram` |
| `php_function_cpu_seconds_total` | counter | `name`, `category` | `collect_cpu` |
| `php_function_memory_peak_bytes_total` | counter | `name`, `category` | on (`collect_memory`) |
| `php_function_memory_retained_bytes_total` | counter | `name`, `category` | on (`collect_memory`) |
| `php_function_input_size_total` | counter | `name`, `category` | on (`collect_sizes`) |
| `php_function_output_size_total` | counter | `name`, `category` | on (`collect_sizes`) |
| `php_entrypoint_calls_total` | counter | `entrypoint`, `status` | `entrypoint_callers` |
| `php_entrypoint_duration_seconds_total` | counter | `entrypoint` | `entrypoint_callers` |
| `php_entrypoint_duration_seconds` | gauge, last value | `entrypoint` | `entrypoint_callers`; expires after `gauge_expiry` |
| `php_entrypoint_duration_seconds_histogram` | histogram | `entrypoint` | `entrypoint_histogram` |
| `php_entrypoint_cpu_seconds_total` | counter | `entrypoint` | `entrypoint_callers` (`entrypoint_cpu`) |
| `php_entrypoint_memory_peak_bytes_total` | counter | `entrypoint` | `entrypoint_callers` (`collect_memory`) |
| `php_function_cpu_calls_total` | counter | `name`, `category` | `collect_cpu` |
| `php_connections_opened_total` | counter | `type`, `target`, `persistent`, `status` | on (`connections`) |
| `php_connection_connect_seconds_total` | counter | `type`, `target`, `persistent` | on (`connections`) |
| `php_connection_connect_seconds` | gauge, last value | `type`, `target`, `persistent` | `last_duration`; expires after `gauge_expiry` |
| `php_connection_connect_seconds_histogram` | histogram | `type`, `target`, `persistent` | `connection_histogram` |
| `php_http_client_requests_total` | counter | `target`, `connection` | on (`connections`) |
| `php_http_client_phase_seconds_total` | counter | `target`, `phase` | on (`connections`) |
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
- Per-function labels are the function's name and its category (`other`:
  your own code and anything uncategorized); a function has one category, so
  the category adds no series. `name="other"` is one series per category.
  Functions of `entrypoint_label_categories` also carry `entrypoint`.
  Argument values never become labels.
- Entrypoint series are inclusive whatever `mode` is, and every call is
  timed, whatever `sample_rate` is.
- Memory peak is the highest PHP heap usage seen at observed function
  boundaries during the call, minus usage at its start: a lower bound, closer
  the more calls are observed. Retained is usage at the end minus at
  the start. Both count PHP-managed memory only. Divide by calls for averages.
- Sizes are shallow: string length, array element count, other types 0.
- CPU time is measured only for functions averaging `cpu_min_duration`:
  `php_function_cpu_seconds_total` covers the calls counted in
  `php_function_cpu_calls_total`. Divide by that, not by all calls.
- `php_errors_total` counts errors raised, before `error_reporting`, `@` and
  error handlers apply.

### Cardinality

At default settings an active function has about 7 series: its `ok` calls,
its total time, its gauge (gone once it is idle), and memory peak, retained
memory, input and output sizes. Each outcome that happened adds one. Since
only your functions and categorized built-ins are observed, there are far
fewer functions than with `functions = all`, where most of a framework
application's functions are the framework's and PHP's own. With `zero_series`,
both histograms and every collector on it is 27 per function. Start with the
defaults, watch `php_prometheus_functions_tracked` and
`php_prometheus_overflow_calls_total`, then set `include` to the namespaces you
own if `other` grows.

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

Share of time spent working, not waiting (needs `collect_cpu`; functions
averaging `cpu_min_duration` have every timed call measured):

```promql
sum by (name) (rate(php_function_cpu_seconds_total[5m]))
  / sum by (name) (rate(php_function_duration_seconds_total[5m]))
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

Slowest endpoints, and how much of their time is waiting (needs
`entrypoint_callers`):

```promql
topk(10, sum by (entrypoint) (rate(php_entrypoint_duration_seconds_total[5m]))
  / sum by (entrypoint) (rate(php_entrypoint_calls_total[5m])))

1 - sum by (entrypoint) (rate(php_entrypoint_cpu_seconds_total[5m]))
  / sum by (entrypoint) (rate(php_entrypoint_duration_seconds_total[5m]))
```

Which endpoint spends the most time in the database (needs
`entrypoint_label_categories` with `db`):

```promql
topk(10, sum by (entrypoint) (rate(php_function_duration_seconds_total{category="db"}[5m])))
```

Connect rate and average connect time per target:

```promql
sum by (type, target) (rate(php_connections_opened_total[5m]))

sum by (type, target) (rate(php_connection_connect_seconds_total[5m]))
  / sum by (type, target) (rate(php_connections_opened_total[5m]))
```

Share of curl transfers that opened a new connection (1: no keep-alive):

```promql
sum by (target) (rate(php_http_client_requests_total{connection="new"}[5m]))
  / sum by (target) (rate(php_http_client_requests_total[5m]))
```

Average memory a call needs while working (needs `collect_memory`):

```promql
sum by (name) (rate(php_function_memory_peak_bytes_total[5m]))
  / sum by (name) (rate(php_function_calls_total[5m]))
```

## Grafana dashboard

[`grafana/php-dashboard.json`](grafana/php-dashboard.json) is a Grafana 13
dashboard (schema v2) with seven tabs: Overview, Functions, Entrypoints,
Connections, Categories, Resources and Runtime. Import it under Dashboards → New → Import.

The bar at the top filters every tab: cluster (`k8s_source_cluster`), one
namespace, component and pod, the labels a Kubernetes scrape usually adds.
Component is the Deployment, StatefulSet, DaemonSet or CronJob, read from the
pod name, so it needs no kube-state-metrics. Each tab adds its own filters:
category and function on Functions and Resources, category on Categories,
entrypoint on Entrypoints, client type and target on Connections. Top panels
show 10. Where your scrapes carry no cluster label, the Cluster filter stays
empty and every panel still works. Panels for settings that are off
(`duration_histogram`, `category_histogram`, `entrypoint_histogram`,
`connection_histogram`, `entrypoint_callers`, `entrypoint_label_categories`,
`collect_cpu`, and `collect_memory` or `collect_sizes` if you turn them off)
say which setting they need.
Per-call averages assume `sample_rate = 1`.

## If PHP crashes

A worker that dies on a signal (`exited on signal 11 (SIGSEGV)` in php-fpm's
log, a 502 from nginx) is a bug to report. What helps most, in this order:

1. The startup line (above, under [Settings](#settings)): the version, PHP
   and the effective settings.
2. Whether it follows the application's mode: the same image with the
   framework's debug mode on and off (`APP_DEBUG`), with a cache warmed at
   build time and without, with a higher `memory_limit`.
3. A backtrace. Release `.so` files keep their symbols, so a backtrace names
   functions and lines. In a container, `core_pattern` is a host setting, and
   a pipe to a host handler (systemd-coredump, apport) keeps the core from the
   pod. Attaching gdb to a worker in a copy of the pod is often simpler
   (the container needs the `SYS_PTRACE` capability). With `pm = static` and
   `pm.max_children = 1`, every request reaches that one worker:

   ```sh
   apt-get install -y gdb
   gdb -p "$(pgrep -f 'php-fpm: pool' | head -1)" -ex continue
   # send one request that crashes; at the SIGSEGV, in gdb:
   bt
   ```

4. `php_prometheus.function_hook = execute` as a test: if the crash goes away,
   it is in the Observer API path.

Turning debug mode off is a workaround, never the fix: the extension must not
depend on how the application runs.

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
- A function whose slot was recycled (idle for `slot_idle_expiry` while the
  table was nearly full) loses its series; if it runs again, its counters
  start at 0 in a new slot. Category totals keep its counts.
- Opcache removes calls to trivial functions at compile time; those calls
  never happen, so they are not counted.
- With `functions = app`, a function excluded by path is not observed even
  when it calls your code back: your callback is observed, the library
  function around it is not.
- With `sample_rate` above 1, the average is `duration_seconds_total` divided
  by `calls_total / sample_rate`.
- A long-running worker's counts reach a scrape up to one second late, and
  an idle one's last counts wait for its next call (`flush_interval`, `0`
  turns that off).

## Development

```bash
phpize && ./configure --enable-php-prometheus && make CFLAGS="-O2 -Wall -Wextra -Werror"
NO_INTERACTION=1 make test
tests/integration/fpm.sh /usr/sbin/php-fpm8.3 modules/php_prometheus.so
bench/run.sh php modules/php_prometheus.so
bench/app.sh php modules/php_prometheus.so
```

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).
Report vulnerabilities privately, as described in [SECURITY.md](SECURITY.md).

## License

[Apache 2.0](LICENSE)
