# Configuration

Every setting, what is observed by default, attribution modes and per-worker counting.

## Settings

All settings are read once at startup (`PHP_INI_SYSTEM`). An invalid value
logs a startup warning naming the setting, and the default is used. One setting is
required: `php_prometheus.enable = 1`. The extension is off until it is set;
every other setting has a default meant for a typical application, and any
of them can be overridden.

## Types

`php_prometheus.type` names what kind of process this is, and changes the
defaults of a few settings to suit it:

| Type | What runs | Changes from the defaults |
|---|---|---|
| `api` | php-fpm, Apache, FrankenPHP, and long-running HTTP servers (Swoole, RoadRunner, Octane) | `entrypoint_exceptions = 1`, `function_metrics = top`, `function_categories = other`, `entrypoint_label_categories` empty, `caller_categories = db,cache,http`, `queries = 1`, `worker_lifecycle = 1` |
| `worker` | long-running CLI: queue consumers, daemons, pollers | `entrypoint_exceptions = 1`, `function_metrics = 1`, `function_categories = other`, `entrypoint_label_categories` empty, `caller_categories = db,cache,http`, `queries = 1`, `entrypoint_liveness = 1`, `worker_lifecycle = 1`, `entrypoint_callers` and `entrypoints` for [Messenger handlers, Laravel jobs and queued listeners](entrypoints.md#workers-and-commands) |
| `cron` | one-shot CLI: scheduled commands, imports, migrations | `entrypoint_exceptions = 1`, `function_metrics = 1`, `function_categories = other`, `entrypoint_label_categories` empty, `caller_categories = db,cache,http`, `queries = 1`, `run_metrics = 1`, `linger = 45`, `linger_until_scraped = 1`, `entrypoints` for [Symfony Console and Artisan commands](entrypoints.md#workers-and-commands), `flush_interval = 0`, `gauge_expiry = 0`, `slot_idle_expiry = 0` |

A setting written in php.ini (or with `-d`) always wins over its type's
value, even when it is written with the built-in value. With `type` unset,
nothing changes: new collectors are on through a type, or when set one by
one. `ini_get()` and `phpinfo()` show the values in use, and the
startup line marks the ones that came from the type. What each type is for:
[workloads](workloads.md).

**With a type, `php_function_*` is about your own code.** The built-ins of the
database, cache, HTTP, file and other categories are still observed and
counted in `php_category_*`, `php_caller_*`, `php_client_*`, the connections
and the entrypoints, but they get no `php_function_*` series of their own
(`function_categories = other`) and no per-endpoint series
(`entrypoint_label_categories` empty). Coming from 2.0 with a type, the
per-endpoint series of database, cache and HTTP functions are gone; to have
them back set `php_prometheus.entrypoint_label_categories = db,cache,http`
(or `db`), and `php_prometheus.function_categories = all` for the built-ins'
own series.

About 10 seconds after a process group starts, its listener writes one line
with the effective settings to the group's standard error (`docker logs`,
php-fpm's log when it runs in the foreground), marking the ones left at their
default and the ones set by the [type](#types):

```
php_prometheus 2.1.3: PHP 8.3.6, type=cron, function_hook=observer (auto), listen=0.0.0.0:9970 (default), functions=app (default), function_metrics=1 (type), mode=self (default), exclude_paths="*/vendor/*,*/var/cache/*" (default), max_functions=4096 (default), max_stack=512 (default), flush_interval=0 (type), gauge_expiry=0 (type), slot_idle_expiry=0 (type), entrypoint_callers="Symfony\Component\HttpKernel\HttpKernel::handleRaw" (default), entrypoints="App\Command\*::execute,App\Command\*::__invoke,App\Console\Commands\*::handle" (type), caller_categories="db,cache,http" (type), function_categories="other" (type), entrypoint_label_categories="" (type), linger=45 (type), linger_until_scraped=1 (type), queries=1, clients=auto (default), clients_disabled=""
```

Commands that only inspect PHP (`php-fpm -m`, `-i`, `-t`, `--ri`) end before
that and print nothing; so do scripts shorter than 10 seconds. With `listen`
empty there is no listener and no line.

After that the extension writes only errors, to the same place
(`log_errors`). When a PHP process dies on a signal, whatever the cause, one
line names the signal, the innermost observed call and the entrypoint:

```
php_prometheus 2.1.3: error: PHP process 4321 crashed: SIGSEGV in or after App\Service\Mailer::send, entrypoint App\Controller\OrderController::create (PHP 7.4.33, function_hook=execute); repeats are logged as a count, every 10 minutes at most
```

The same crash again (same signal, call and entrypoint) adds one line with a
count, every 10 minutes at most. A process killed with `SIGKILL` (the kernel's
out-of-memory killer) can't be seen, and neither can crashes of processes where
something else handles these signals already (FrankenPHP, Apache).
`php_process_crashes_total` counts the same crashes, for an alert. A
php-fpm that daemonizes has no standard error: run it in the foreground.

| Setting | Default | |
|---|---|---|
| `php_prometheus.enable` | `0` | `1`: the extension is on. `0`: off, no hook is registered at all, zero cost |
| `php_prometheus.log_errors` | `1` | one line on standard error when a PHP process [crashes](#settings), and for the extension's own errors, and `php_process_crashes_total`; `0`: no crash handler, no such lines and no such metric |
| `php_prometheus.type` | empty | `api`, `worker` or `cron`: [defaults for that kind of process](#types); empty: the built-in defaults |
| `php_prometheus.listen` | `0.0.0.0:9970` | IP literal and port, or a port range (`0.0.0.0:9970-9999`, first free port); empty: no listener |
| `php_prometheus.mode` | `self` | `self`, `leaf` or `inclusive` (below) |
| `php_prometheus.function_metrics` | `0` (`top` with `type = api`, `1` with `worker` and `cron`) | `1`: a series per function (`php_function_*`); `top`: series for the [top functions](#top-functions) only, the rest in their category's `name="other"`; `0`: calls are still observed and counted in their category (`php_category_*`), and only functions of `entrypoint_label_categories` keep series, labelled by entrypoint ([workloads](workloads.md)) |
| `php_prometheus.function_categories` | `all` (`other` with any type) | the categories whose functions get `php_function_*` series, of their own, in `name="other"` and in the [top](#top-functions): `all`, or a comma-separated list of category names (`other` is your own code and everything uncategorized). Built-ins of the other categories are still observed and counted in `php_category_*`, callers, clients and connections. A function named by `include` or a `categories` rule keeps its series. No effect with `function_metrics = 0` |
| `php_prometheus.function_series` | `10` | with `function_metrics = top`: how many functions by own time, and how many by retained memory, get series (1 to 1000), so at most twice this many; and how many [caller pairs](#callers) do |
| `php_prometheus.caller_categories` | empty (`db,cache,http` with any type) | categories whose calls are also counted [by the function that made them](#callers), `php_caller_*` |
| `php_prometheus.functions` | `app` | `app`: your own functions and the built-ins of `app_categories`; `all`: every function ([below](#what-is-tracked)) |
| `php_prometheus.exclude_paths` | `*/vendor/*,*/var/cache/*` | comma-separated globs on the file a function is defined in; with `functions = app`, functions from matching files are not observed |
| `php_prometheus.include` | empty | comma-separated globs; only matching functions get their own series, the rest go to `name="other"`; a match is observed even outside the app's code |
| `php_prometheus.exclude` | `strlen,count,sizeof,is_*,...` | comma-separated globs; matching functions are not observed at all |
| `php_prometheus.max_functions` | `4096` | functions with their own slot (64 to 16384); entrypoint-labelled functions, caller pairs and errors per entrypoint share the table |
| `php_prometheus.auth_token_file` | empty | file holding a bearer token required on `/metrics` |
| `php_prometheus.collect_cpu` | `1` | thread CPU time per call (two syscalls per measured call), for functions averaging `cpu_min_duration` |
| `php_prometheus.collect_memory` | `1` | memory peak and retained per call |
| `php_prometheus.collect_sizes` | `1` | argument and return value sizes per call |
| `php_prometheus.categories` | empty | extra categories: `queue:AMQPChannel::*,AMQPQueue::*;db:Doctrine\DBAL\*`; a match is observed even outside the app's code |
| `php_prometheus.gauge_expiry` | `15` | seconds without a call after which a function's gauge is left out of scrapes; set it to your scrape interval; `0`: never |
| `php_prometheus.duration_histogram` | `0` | `php_function_duration_seconds_histogram`, for percentiles: 17 series per function |
| `php_prometheus.category_histogram` | `0` | `php_category_duration_seconds_histogram` |
| `php_prometheus.entrypoint_callers` | `Symfony\\Component\\HttpKernel\\HttpKernel::handleRaw` (Symfony) | comma-separated globs on display names: the [dispatchers](entrypoints.md#entrypoints) whose callables are entrypoints |
| `php_prometheus.entrypoint_passthrough` | empty | comma-separated globs: frames skipped between a dispatcher and its entrypoint (Laravel's `callAction`) |
| `php_prometheus.entrypoints` | empty | comma-separated globs on display names: [functions that are entrypoints](entrypoints.md#named-entrypoints) whoever calls them, like `App\Command\*::execute` |
| `php_prometheus.entrypoint_histogram` | `0` | `php_entrypoint_duration_seconds_histogram` |
| `php_prometheus.entrypoint_label_categories` | `db,cache,http` (empty with any type) | categories whose functions get an `entrypoint` label, e.g. `db,cache,http`: which endpoint calls the database |
| `php_prometheus.entrypoint_connections` | `1` | [connects and curl transfers by entrypoint](connections.md#by-entrypoint); only with entrypoints on and `connections` on |
| `php_prometheus.entrypoint_errors` | `1` | [errors by entrypoint](entrypoints.md#errors-per-entrypoint) and level, `php_entrypoint_errors_total`; only with entrypoints on |
| `php_prometheus.entrypoint_exceptions` | `0` (`1` with any type) | [exceptions by class](entrypoints.md#exceptions-per-entrypoint) that escaped an entrypoint, `php_entrypoint_exceptions_total`; only with entrypoints on |
| `php_prometheus.queries` | `0` (`1` with any type) | [client operations](clients.md): SQL queries and transactions, Redis commands, RabbitMQ and Kafka operations by type, target, operation, resource and caller, `php_client_*` |
| `php_prometheus.clients` | `auto` | with `queries`: the clients covered, `auto` (every one) or a comma-separated list of `pdo`, `mysqli`, `pgsql`, `redis`, `predis`, `amqp`, `amqplib`, `rdkafka` |
| `php_prometheus.clients_disabled` | empty | with `queries`: clients left out, from the same list; they are not hooked at all |
| `php_prometheus.query_fingerprint` | `0` | with `queries`: a [`query_id`](clients.md#query-fingerprint) label per normalized SQL statement, and its text in `php_client_query_info`; puts the schema on `/metrics` |
| `php_prometheus.entrypoint_liveness` | `0` (`1` with `type = worker`) | [entrypoint calls in progress](entrypoints.md#liveness), how long the oldest has run, and when the last one ended; only with entrypoints on |
| `php_prometheus.worker_lifecycle` | `0` (`1` with `api` and `worker`) | [each process's age, units of work and memory](#worker-lifecycle), `php_worker_*` and `php_memory_limit_bytes` |
| `php_prometheus.run_metrics` | `0` (`1` with `type = cron`) | CLI only: the [run's](workloads.md#cron-stay-up-to-be-scraped) start, end, duration and exit code, `php_run_*` |
| `php_prometheus.linger` | `0` (`45` with `type = cron`) | CLI only: seconds to keep the listener up after the run ends, so Prometheus scrapes it (0 to 3600); never in php-fpm or other servers |
| `php_prometheus.linger_until_scraped` | `0` (`1` with `type = cron`) | with a `linger`: end it as soon as a scrape that began after the run has been fully written; `linger` is then the longest the process waits. The exit code is the run's either way |
| `php_prometheus.connections` | `1` | [connect calls and curl transfers](connections.md#connections), by target |
| `php_prometheus.connection_targets` | empty (all) | comma-separated globs on `target`; other targets count as `target="other"` |
| `php_prometheus.connection_lifetime` | `1` | [open connections](connections.md#open-connections) and the oldest one's age, `php_connections_open` and `php_connection_age_seconds_max`, curl's included ([curl](connections.md#curl)) |
| `php_prometheus.connection_histogram` | `0` | `php_connection_connect_seconds_histogram` |

The [advanced settings](#advanced-settings) are internal limits and knobs:
they stay settable, but most applications never write them.

Globs use `*` and `?`, case-insensitive. `include`, `exclude` and
`categories` match the metric's `name`: `json_decode`, `App\Repo::find`,
`{closure}@/srv/app/src/Kernel.php:42`; `exclude_paths` matches the full path
of the file a function is defined in.

The listener binds to every interface (`0.0.0.0:9970`) by default, so
Prometheus can scrape a pod or container. The metrics name your functions and
the hosts your app connects to: on a machine reachable from outside, set
`php_prometheus.listen = 127.0.0.1:9970` or use `auth_token_file`.

## Top functions

`function_metrics = top` (the `api` default) answers "which functions are
slow anywhere, and which keep memory" with a bounded number of series per
pod, whatever the app does. Every observed function is still counted in its
own slot, so the hot path is the same as with `1`. The choice is made by the
listener at each scrape:

- the `function_series` functions (default 10) with the most own time, and
  the `function_series` with the most retained memory, get `php_function_*`
  series: at most 20 functions, about 140 series per pod at the defaults;
- every other function is added to its category's `name="other"`, so
  category totals and sums over `name` stay exact;
- the ranking uses totals since the function's slot was claimed, which move
  slowly, and it is **sticky**: a function that got in stays in while its
  slot lives (until `slot_idle_expiry` recycles it), so its counters never
  come and go between scrapes, which would break `rate()`. A function that
  becomes heavy later waits for a free place;
- each pod ranks its own functions, so two pods may show different sets;
- functions of `entrypoint_label_categories` keep their series, as with `0`;
- with a type, only your own functions compete: built-ins are outside
  `function_categories`, so they never take a top place (and spend no named
  slot, so `php_prometheus_functions_tracked` is lower and `max_functions`
  goes further). `function_categories = all` ranks them again.

It costs one pass over the function table per scrape and nothing per call.
For the full picture, set `function_metrics = 1` on one pod (a canary).

## Callers

`caller_categories` (`db,cache,http` with any type) answers "which of my
functions calls the database". A call of those categories is counted a
second time, in a slot of its pair with its **caller**: the nearest observed
function below it. With `functions = app` that is your own code, since the
ORM, query builder or client library in between (Doctrine, Eloquent, Predis)
isn't observed, so no stack walk is needed: the extension already knows it.

```
php_caller_calls_total{name="PDOStatement::execute",category="db",caller="App\\Repository\\OrderRepository::findOpen",status="ok"} 1840
php_caller_duration_seconds_total{name="PDOStatement::execute",category="db",caller="App\\Repository\\OrderRepository::findOpen"} 3.62
```

- `caller=""`: nothing observed below the call (bootstrap code, `exclude = *`).
- A family of its own: `php_function_*` and `php_category_*` don't change,
  and caller doesn't multiply the `entrypoint` label.
- Pairs live in `max_functions`. Over it, `name="other",caller="other"` per
  category.
- With `function_metrics = top`, only the `function_series` pairs with the
  most time get series of their own (sticky, as above); every other pair is
  added to one `caller="other"` series per function, so summing by `name`
  still gives every call. With `1` or `0`, every pair has its series.
- Cost: one more slot add per call of those categories.
- The duration is the whole call, whatever `mode` is.

An entity getter that triggers lazy loading shows up as the caller of the
queries it runs: usually where an N+1 sits.

## Client operations

`queries = 1` (on with any type) counts what the app asks of its databases,
caches and brokers: SQL queries and transactions, Redis commands, RabbitMQ
and Kafka operations, by type, target, operation, resource (a table, a Redis
database, a queue or topic) and caller, never their values. Every client the
app uses is covered (`clients = auto`); `clients_disabled` leaves some out.
Everything about them is in [clients](clients.md), the statement
fingerprint (`query_fingerprint`) included.

## Worker lifecycle

`worker_lifecycle = 1` (on with `api` and `worker`) follows the processes
themselves: in a long-running worker, memory that only grows ends in a
`memory_limit` fatal error, and a recycled worker resets its age.

```
php_worker_age_seconds_max 7212.5        # the oldest live process
php_worker_units_handled_max 18234       # entrypoint calls that one has handled
php_worker_memory_bytes_max 96468992     # highest heap usage at a unit's end, any process
php_memory_limit_bytes 134217728
```

`memory_bytes_max` against `memory_limit_bytes` shows a worker growing
towards its limit; which handler leaks is
`php_entrypoint_memory_retained_bytes_total`. Aggregated per process group,
no `pid` label. Units are outermost entrypoint calls, so they need
entrypoints. Cost: 24 bytes of shared memory per process (24 KiB, made only
when the setting is on) and two atomic writes per unit, none per function
call.

## What is tracked

With the default `functions = app`, a function is observed when it is:

- **yours**: a PHP function, method or closure defined in a file that doesn't
  match `exclude_paths` (default `*/vendor/*,*/var/cache/*`: where Composer
  installs libraries and frameworks, and Symfony's generated code),
  except constructors, whose time stays in the function that ran `new`
  (`app_constructors = 1` observes them too);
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
its built-ins again; `functions = all` observes every function.

Frameworks keep generated code outside `vendor/`. The default covers
Symfony's (`var/cache/`, the compiled container and proxies); for others, set
`exclude_paths`:

```ini
; Laravel: compiled views and cached bootstrap files
php_prometheus.exclude_paths = */vendor/*,*/storage/framework/*,*/bootstrap/cache/*
```

To see one library anyway, give it a category:

```ini
php_prometheus.categories = orm:Doctrine\ORM\*
```

## Modes

| Mode | Records | Answers |
|---|---|---|
| `self` (default) | every call; duration minus its observed children | which of your own functions to blame: its own code and the library code it calls, without the database, cache and HTTP calls it makes |
| `leaf` | calls during which no other observed function was called | where time is actually spent: `PDOStatement::execute`, `curl_exec`, `json_decode` |
| `inclusive` | every call, full duration | how long a whole operation takes; full error rates |

The typical leaves are built-ins. With a type they have no `php_function_*`
series (`function_categories = other`), so with `mode = leaf` add the
categories you want to see to `function_categories` (`db,cache,http,other`),
or set `all`; their time is in `php_category_*` either way.

## Many workers: flush_interval

Every worker adds to the same counters of a function, so under several busy
workers on several cores the counters' cache line moves between cores on each
call: on a 2-CPU VM, two workers calling one small function paid about 400 ns
per call instead of 130, and a php-fpm request making 5,000 such calls took
4 times as long ([bench](../bench/README.md#contention-between-workers)).

So by default (`flush_interval = 1000`) each worker (each thread under ZTS)
adds to a private copy of the counters it touched with plain adds, and adds that to the shared counters at each request end, and at most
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

## Advanced settings

Internal limits and knobs. Each keeps its default when not set, like every
other setting.

| Setting | Default | |
|---|---|---|
| `php_prometheus.function_hook` | `auto` | how calls are seen: `observer` (the Observer API, PHP 8), `execute` (wrapping `zend_execute_ex`, as on PHP 7); `auto`: `observer`, except `execute` on PHP 7 and on [8.1.0 to 8.1.2](runtimes.md#php-810-to-812) |
| `php_prometheus.max_stack` | `512` | open calls tracked per thread (64 to 8192) |
| `php_prometheus.max_entrypoints` | `256` | entrypoints with their own series (16 to 4096), apart from `max_functions` |
| `php_prometheus.max_targets` | `256` | target slots (16 to 4096), apart from `max_functions`; beyond it, `target="other"` |
| `php_prometheus.max_queries` | `512` | client operation shapes with their own series (16 to 4096), in a region of their own; beyond it, every label `other`; also how many statements `query_fingerprint` stores |
| `php_prometheus.sample_rate` | `1` | time 1 call in N; every call is still counted |
| `php_prometheus.buckets` | `0.00005,...,1` | 1 to 15 increasing histogram bounds, in seconds |
| `php_prometheus.user` | `nobody` | user the listener switches to when PHP starts as root |
| `php_prometheus.cpu_min_duration` | `0.001` | with `collect_cpu`, the CPU clock is read only for functions whose average timed duration is at least this many seconds; `0`: every timed call |
| `php_prometheus.flush_interval` | `1000` | milliseconds (10 to 60000), or `0`: each worker adds up its counts privately and adds them to the shared counters at each request end and at most this long apart, instead of an atomic add per counter per call; `0`: an atomic add per call, every count visible at once ([below](#many-workers-flush_interval)) |
| `php_prometheus.last_duration` | `1` | the last-value gauge `php_function_duration_seconds` |
| `php_prometheus.slot_idle_expiry` | `300` | seconds without a call after which a function's slot is recycled, while over 90% of `max_functions` are taken; its counts stay in the category totals. The same for entrypoints, targets and client operations, each in its own table; `0`: never |
| `php_prometheus.zero_series` | `0` | `1`: also write series whose value is 0 (every status, category and error level) |
| `php_prometheus.app_categories` | `db,cache,http,net,fs,proc,sleep` | with `functions = app`, the categories whose built-ins are observed: where code waits, not where it computes |
| `php_prometheus.app_constructors` | `0` | with `functions = app`, `1` also observes constructors defined in your code |
| `php_prometheus.entrypoint_cpu` | `1` | thread CPU time per entrypoint call (two syscalls per request); only with entrypoints on (`entrypoint_callers` or `entrypoints` set) |
