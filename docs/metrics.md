# Metrics

Every metric, its labels and what it counts, and how many series to expect.

## Metrics

| Metric | Type | Labels | Default |
|---|---|---|---|
| `php_function_calls_total` | counter | `name`, `category`, `status` | `function_metrics` |
| `php_function_duration_seconds_total` | counter | `name`, `category` | `function_metrics` |
| `php_function_duration_seconds` | gauge, last value | `name`, `category` | `last_duration`; expires after `gauge_expiry` |
| `php_function_duration_seconds_histogram` | histogram | `name`, `category` | `duration_histogram` |
| `php_function_cpu_seconds_total` | counter | `name`, `category` | `collect_cpu` |
| `php_function_memory_peak_bytes_total` | counter | `name`, `category` | on (`collect_memory`) |
| `php_function_memory_retained_bytes_total` | counter | `name`, `category` | on (`collect_memory`) |
| `php_function_input_size_total` | counter | `name`, `category` | on (`collect_sizes`) |
| `php_function_output_size_total` | counter | `name`, `category` | on (`collect_sizes`) |
| `php_entrypoint_calls_total` | counter | `entrypoint`, `status` | entrypoints on |
| `php_entrypoint_duration_seconds_total` | counter | `entrypoint` | entrypoints on |
| `php_entrypoint_duration_seconds` | gauge, last value | `entrypoint` | entrypoints on; expires after `gauge_expiry` |
| `php_entrypoint_duration_seconds_histogram` | histogram | `entrypoint` | `entrypoint_histogram` |
| `php_entrypoint_cpu_seconds_total` | counter | `entrypoint` | entrypoints on (`entrypoint_cpu`) |
| `php_entrypoint_memory_peak_bytes_total` | counter | `entrypoint` | entrypoints on (`collect_memory`) |
| `php_entrypoint_memory_retained_bytes_total` | counter | `entrypoint` | entrypoints on (`collect_memory`) |
| `php_entrypoint_function_calls_total` | counter | `entrypoint` | entrypoints on |
| `php_entrypoint_errors_total` | counter | `entrypoint`, `level` | `entrypoint_errors` |
| `php_entrypoints_in_progress` | gauge | `entrypoint` | `entrypoint_liveness` (on with `type = worker`) |
| `php_entrypoint_oldest_in_progress_seconds` | gauge | `entrypoint` | `entrypoint_liveness` |
| `php_entrypoint_last_end_time_seconds` | gauge | `entrypoint` | `entrypoint_liveness` |
| `php_worker_age_seconds_max` | gauge | | `worker_lifecycle` (on with `api` and `worker`) |
| `php_worker_units_handled_max` | gauge | | `worker_lifecycle` |
| `php_worker_memory_bytes_max` | gauge | | `worker_lifecycle` |
| `php_memory_limit_bytes` | gauge | | `worker_lifecycle`, when `memory_limit` is set |
| `php_run_start_time_seconds` | gauge | | `run_metrics` (on with `type = cron`) |
| `php_run_end_time_seconds`, `php_run_duration_seconds`, `php_run_exit_code` | gauge | | `run_metrics`, once the run ended |
| `php_entrypoint_exceptions_total` | counter | `entrypoint`, `class` | `entrypoint_exceptions` (on with any `type`) |
| `php_entrypoint_connections_opened_total` | counter | `entrypoint`, `type`, `target`, `persistent`, `status` | `entrypoint_connections` |
| `php_entrypoint_connection_connect_seconds_total` | counter | `entrypoint`, `type`, `target`, `persistent` | `entrypoint_connections` |
| `php_entrypoint_http_client_requests_total` | counter | `entrypoint`, `target`, `connection` | `entrypoint_connections` |
| `php_function_cpu_calls_total` | counter | `name`, `category` | `collect_cpu` |
| `php_client_operations_total` | counter | `type`, `target`, `operation`, `resource`, `caller`, `status` | `queries` (on with any `type`) |
| `php_client_operation_duration_seconds_total` | counter | `type`, `target`, `operation`, `resource`, `caller` | `queries` |
| `php_client_operation_duration_seconds` | gauge, last value | `type`, `target`, `operation`, `resource`, `caller` | `queries` and `last_duration`; expires after `gauge_expiry` |
| `php_client_messages_total` | counter | `type`, `target`, `operation`, `resource`, `caller` | `queries`, RabbitMQ and Kafka |
| `php_client_message_bytes_total` | counter | `type`, `target`, `operation`, `resource`, `caller` | `queries`, RabbitMQ and Kafka |
| `php_client_misses_total` | counter | `type`, `target`, `operation`, `resource`, `caller` | `queries`, Redis |
| `php_client_redeliveries_total` | counter | `type`, `target`, `operation`, `resource`, `caller` | `queries`, RabbitMQ |
| `php_client_errors_total` | counter | `type`, `target`, `operation`, `resource`, `caller`, `error` | `queries` |
| `php_client_query_info` | gauge, always 1 | `query_id`, `statement` | `query_fingerprint`, which also adds `query_id` to every `php_client_*` series |
| `php_caller_calls_total` | counter | `name`, `category`, `caller`, `status` | `caller_categories` (on with any `type`) |
| `php_caller_duration_seconds_total` | counter | `name`, `category`, `caller` | `caller_categories` (on with any `type`) |
| `php_connections_opened_total` | counter | `type`, `target`, `persistent`, `status` | on (`connections`) |
| `php_connection_connect_seconds_total` | counter | `type`, `target`, `persistent` | on (`connections`) |
| `php_connection_connect_seconds` | gauge, last value | `type`, `target`, `persistent` | `last_duration`; expires after `gauge_expiry` |
| `php_connection_connect_seconds_histogram` | histogram | `type`, `target`, `persistent` | `connection_histogram` |
| `php_connections_open` | gauge | `type`, `target`, `persistent` | `connection_lifetime` |
| `php_connection_age_seconds_max` | gauge | `type`, `target`, `persistent` | `connection_lifetime` |
| `php_http_client_requests_total` | counter | `target`, `connection` | on (`connections`) |
| `php_http_client_phase_seconds_total` | counter | `target`, `phase` | on (`connections`) |
| `php_category_calls_total` | counter | `category` | on |
| `php_category_duration_seconds_total` | counter | `category` | on |
| `php_category_duration_seconds_histogram` | histogram | `category` | `category_histogram` |
| `php_errors_total` | counter | `level` | on |
| `php_process_crashes_total` | counter | | on (`log_errors`) |
| `php_gc_runs_total`, `php_gc_collected_total` | counter | | on |
| `php_autoload_calls_total`, `php_autoload_seconds_total` | counter | | on |
| `php_prometheus_*` | | | about the extension itself; `php_prometheus_info` also names the `framework` (with its `framework_version`, where the framework has a version constant) whose main class is loaded and the `process_manager` (`php-fpm`, `apache`, `cli`, `cli-server`, `frankenphp`, `litespeed`, `fastcgi`, `roadrunner`): empty when unknown, and the framework is empty until a request has ended with its classes loaded |

Each metric's `# HELP` line says exactly what it counts. In short:

- `php_function_*` need `function_metrics = 1` or `top`, except the series of
  functions in `entrypoint_label_categories` (labelled by entrypoint), which
  are written either way while entrypoints are on. With `top`, only the
  [top functions](configuration.md#top-functions) have series and the rest
  are in `name="other"`. With `function_metrics = 0` calls still count in
  `php_category_*`, and there is no `name="other"` series and no
  `php_prometheus_overflow_calls_total`.
- Only the categories of `function_categories` have `php_function_*` series,
  `name="other"` included: with a type that is `other`, your own code, so a
  built-in (PDO, mysqli, Redis, curl, APCu, the file functions) has none. It
  is still observed: `php_category_*` (totals included), `php_caller_*`,
  `php_client_*`, the connections and `php_entrypoint_function_calls_total`
  count it. A function named by `include` or a `categories` rule keeps its
  series.
- `php_entrypoint_function_calls_total` counts the observed function calls
  made during each entrypoint call, nested ones included. Divided by
  `php_entrypoint_calls_total` it is calls per request, which jumps when a
  deploy adds a loop or an N+1. Observed functions only: it moves when the
  app's code path changes, not when a library's does.
- `php_caller_*` count the calls of `caller_categories` by the nearest
  observed function below them ([callers](configuration.md#callers)).
- `php_client_*` count client operations: SQL queries and transactions,
  Redis commands, RabbitMQ and Kafka operations, by type, target, operation,
  resource (the first table, the Redis database, the queue or topic) and
  caller, never their values ([clients](clients.md)). Their `status` is
  `ok`, `error` (the call threw or reported a failure through its result)
  or `abort`.
- `php_run_*` describe one CLI run: one process group is one run, so they
  need no label; the pod names the run. "Did it run" is whether the series
  exist, "did it succeed" is `php_run_exit_code == 0`.

- `status="abort"` means the call never returned or threw: `exit()`, a fatal
  error or a timeout ended it.
- Gauges by default, like nginx-prometheus-module: a histogram multiplies
  every function by its bucket count (17 series where a gauge is one). The
  last-value gauge is left out of a scrape once its function has had no call
  for `gauge_expiry` seconds. Counters stay, since a counter that comes and
  goes loses increments in `rate()`. A function's counters appear at its first
  measured call, zeros included; a status, category or error level that has
  not happened yet is not written (`zero_series` writes it).
- Per-function labels are the function's name and its category (`other`:
  your own code and anything uncategorized); a function has one category, so
  the category adds no series. `name="other"` is one series per category of
  `function_categories`. Functions of `entrypoint_label_categories` also
  carry `entrypoint` (none with a type, which sets it empty).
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
- `php_process_crashes_total` counts PHP processes that died on SIGSEGV,
  SIGBUS, SIGFPE, SIGILL or SIGABRT, whatever the cause: one series per pod,
  `0` from the start, so the first crash shows in `increase()`. A process
  that is killed (the kernel's out-of-memory killer,
  `request_terminate_timeout`) is not counted.
- With opcache on, a function whose body only returns a constant
  (`function enabled() { return true; }`) is inlined by the optimizer: it never
  runs, so it is never counted.

## Cardinality

At default settings an active function has 9 series: its `ok` calls, its
total time, its gauge (gone once it is idle), CPU time and CPU calls, and
memory peak, retained memory, input and output sizes. Each outcome that happened adds one. Since
only your functions and categorized built-ins are observed, there are far
fewer functions than with `functions = all`, where most of a framework
application's functions are the framework's and PHP's own. With `zero_series`,
both histograms and every collector on it is 28 per function. Start with the
defaults, watch `php_prometheus_functions_tracked` and
`php_prometheus_overflow_calls_total`, then set `include` to the namespaces you
own if `other` grows.

With a type, built-ins are not counted at all: `function_categories = other`
and an empty `entrypoint_label_categories` leave only your own functions in
`php_function_*`. In 2.0 the largest family was one series set per built-in
function per endpoint (`entrypoint_label_categories = db,cache,http`); it is
gone unless you set that again.

With `function_metrics = top` (the `api` default), the count no longer
depends on the app, and only your own functions compete: at most 2 × `function_series` functions (20 at the
default) have series, about 140 per pod, plus `function_series` caller pairs
and one `caller="other"` series per database, cache or HTTP function. That
is what keeps function series on in production: 2,000 functions × 7 series
× 40 pods is over 500,000 series with `1`, and about 6,000 with `top`.

Client operations: an operation shape (type, target, operation, resource,
caller) has 3 series (its `ok` calls, its total time and its gauge), plus one
per other status and one per count it moves (messages and bytes for queues,
misses for Redis reads, redeliveries for RabbitMQ). Shapes are bounded by
`max_queries` (512), and with `function_metrics = top` only
`function_series` of them keep their caller: the rest are one
`caller="other"` series set per type, target, operation and resource. The
values each label can take: `operation` a few keywords for SQL and queues,
the commands an app uses for Redis (a few hundred at most); `resource` the
tables, databases, queues and topics the app uses; `error` 18 names.
