# Workloads

The three types of PHP process, `api`, `worker` and `cron`, what each turns on, and how a cron that runs for a second still reaches Prometheus without a Pushgateway.

A PHP process is one of three types, and each has its own unit of work:

| Type | What runs | Unit of work (the entrypoint) |
|---|---|---|
| `api` | php-fpm, Apache, FrankenPHP, and long-running HTTP servers (Swoole, RoadRunner, FrankenPHP worker mode, Octane) | the request's controller |
| `worker` | long-running CLI: queue consumers, daemons and pollers | the message handler, or one loop iteration |
| `cron` | one-shot CLI: scheduled commands, imports, migrations, batch scripts | the command |

The same image usually runs all three, so give each its own ini file instead
of one shared by every SAPI, and name its type:

```ini
php_prometheus.enable = 1
php_prometheus.type   = worker
```

`php_prometheus.type` sets the defaults that suit that type; anything written
in the file still wins ([configuration](configuration.md#types)). With
`type` unset, the built-in defaults apply, which are an API's.

| | `api` | `worker` | `cron` |
|---|---|---|---|
| Function series (`function_metrics`) | [top 10 by time and by memory](configuration.md#top-functions) | all | all |
| Database, cache and HTTP calls by the function that made them (`caller_categories`) | on | on | on |
| Function calls per entrypoint call | on | on | on |
| Entrypoints | on | where the framework calls handlers through a callable, or [named](entrypoints.md#named-entrypoints) | [named](entrypoints.md#named-entrypoints): `App\Command\*::execute` |
| Connections | on | on | on |
| Counts reach the shared counters (`flush_interval`) | each request end, at most 1 s apart | at most 1 s apart | at once (`0`) |
| Idle gauges and slots expire | yes | yes | no (`gauge_expiry = 0`, `slot_idle_expiry = 0`) |
| Exceptions by class (`entrypoint_exceptions`) | on | on | on |
| Extra | | | linger after the work |

## api: entrypoints, and the top functions

An API process runs thousands of function calls per request, and across
endpoints it reaches most of the app's code. A series per function then
costs the most and says the least: the question is which endpoint is slow
and what it waits on, and entrypoints, errors per entrypoint and connections
answer it. What's left of functions is the short list worth fixing: the
slowest and the most memory-keeping ones, and which of your functions run
the queries. That's what `type = api` gives:

```ini
; fpm/conf.d/99-prometheus.ini
php_prometheus.enable = 1
php_prometheus.type   = api
```

`api` adds to the built-in defaults:

- **`function_metrics = top`**: series for the 10 functions with the most own
  time and the 10 retaining the most memory, per pod, sticky so `rate()`
  works; every other function is in its category's `name="other"`
  ([top functions](configuration.md#top-functions)). About 140 series per
  pod, whatever the app does.
- **`caller_categories = db,cache,http`**: database, cache and HTTP calls by
  the app function that made them, `php_caller_*`; the top 10 pairs by time
  get series, the rest are `caller="other"` per function
  ([callers](configuration.md#callers)).
- **exceptions by class per endpoint** (`entrypoint_exceptions`), like every
  type.

Every type also gets function calls per request
(`php_entrypoint_function_calls_total`): one series per entrypoint that
jumps when a deploy adds a loop or an N+1.

Also kept: the category totals (`php_category_*`: how much time goes to the
database, cache, HTTP), the database, cache and HTTP functions per entrypoint
(`entrypoint_label_categories`), entrypoints (calls, time, CPU, memory, last
duration), errors per entrypoint, connects and curl transfers by target and
by entrypoint, open connections, the runtime metrics.

"I need every function" has two answers: `top` for always-on, and one canary
pod with `function_metrics = 1` for the full picture. To spend nothing on functions at all, not even the
~100 ns per call that keeps the category totals, set `exclude = *`
instead: entrypoints, errors and connections still work, and categories go
too.

## worker: functions on

A worker handles one message after another for hours. Its work is less
varied than an API's, and functions are how you see where a handler spends
its time:

```ini
; the worker's CLI ini
php_prometheus.enable = 1
php_prometheus.type   = worker
```

Whether each handler becomes an entrypoint depends on how the framework calls
it: the dispatcher must call it through a callable decided at runtime
([entrypoints](entrypoints.md)). Check for `php_entrypoint_calls_total` after a
few messages. If there is none, the framework calls handlers by a fixed method
name: name them with `php_prometheus.entrypoints`
([named entrypoints](entrypoints.md#named-entrypoints)). Then
`php_entrypoint_memory_retained_bytes_total` per handler shows which one
leaks.

## cron: functions on, and stay up to be scraped

A cron command often finishes in a second, long before Prometheus first
scrapes it. Its listener lives as long as the PHP process, so the process has
to wait after the work. Prometheus also has to count each run's counters from
0, which the [query side](#counting-a-run-from-0) handles.

Symfony Console calls `$this->execute()` by a fixed method name, so a command
is not an entrypoint by its caller: name it.

```ini
; cli/conf.d/99-prometheus.ini, mounted only into the cron's container
extension                    = php_prometheus.so
php_prometheus.enable        = 1
php_prometheus.type          = cron
php_prometheus.entrypoints   = "App\Command\*::execute"
php_prometheus.exclude_paths = "*/vendor/*,*/var/cache/*,/etc/php/prometheus/*"
auto_prepend_file            = /etc/php/prometheus/linger.php
```

- `extension`: only where the image loads the extension for php-fpm alone
  (`php -m` in the image doesn't list it). Images built with
  `docker-php-ext-enable` load it for every SAPI already.
- `type = cron` sets `function_metrics = 1`, `flush_interval = 0` (every
  count reaches the shared counters at once; with the default, the last
  second of counts would wait for the request end, which comes after the
  linger) and `gauge_expiry = 0`, `slot_idle_expiry = 0` (nothing the run
  produced expires while it waits).
- `entrypoints`: the command's run as one entrypoint, with its time, CPU,
  memory and outcome (`status="exception"` when it threw).
- `exclude_paths`: keeps the linger's own code out of the metrics. Setting it
  replaces the default, so the default paths are repeated.

### linger.php

```php
<?php
// Waits with time_sleep_until and logs with error_log: neither is in an
// observed category, and this file is in exclude_paths, so the wait adds
// nothing to the metrics.
register_shutdown_function(static function (): void {
    register_shutdown_function(static function (): void {
        $seconds = 45;
        error_log(sprintf('php_prometheus linger: start %s, %ds', date('H:i:s'), $seconds));
        time_sleep_until(microtime(true) + $seconds);
        error_log(sprintf('php_prometheus linger: done %s', date('H:i:s')));
    });
});
```

A shutdown function registered from a shutdown function runs after all the
others, so the wait starts once the command and the framework's own shutdown
code are done. It runs whether the command succeeded, failed or called
`exit()`, and the exit code is unchanged. A shell wrapper (`php …; sleep 45`)
does not work: the listener exits with the last PHP process.

How long: discovery of the new pod, Prometheus applying discovery changes (at
most every 5 seconds), then up to one scrape interval before the first scrape.
About three scrape intervals is safe: 45 seconds for 15-second scrapes.

### Scraping a Job's pods

A ServiceMonitor needs a Service. A headless one lists the run's pod as soon
as it exists:

```yaml
apiVersion: v1
kind: Service
metadata:
  name: send-reminders
  labels:
    component: send-reminders
spec:
  clusterIP: None
  publishNotReadyAddresses: true
  selector:
    component: send-reminders   # set on the CronJob's pod template
  ports:
    - name: php-metrics
      port: 9970
      targetPort: 9970
---
apiVersion: monitoring.coreos.com/v1
kind: ServiceMonitor
metadata:
  name: send-reminders
spec:
  selector:
    matchLabels:
      component: send-reminders
  endpoints:
    - port: php-metrics
      interval: 15s
```

A PodMonitor works the same way, without the Service.

## Counting a run from 0

Prometheus sees a run's counters for the first time when they already hold
their final values, and every later scrape repeats them. `increase()` and
`rate()` only measure change between samples, so the whole run counts as 0.
This is the usual reason for a Pushgateway.

The fix is in the query: a series that did not exist when the window started
began at 0, so its whole value is its increase.

```promql
(max_over_time(php_function_calls_total[5m]) unless php_function_calls_total offset 5m)
  or increase(php_function_calls_total[5m])
```

`x offset 5m` finds the series only if it already existed 5 minutes ago. Those
that did go through `increase()` as usual, counter resets included. Divide by
the window in seconds for a rate. The same rule counts a function first called
in a long-running process from its first call. The
[Grafana dashboard](grafana.md) uses it in every panel; [PromQL
starters](promql.md#short-lived-processes) has more examples.

With the linger and this query, each run is a pod with its own series, and the
dashboard shows it like any other component: calls, time, errors and
connections per run, summed over the runs in the time range. No Pushgateway,
no client library, no code change.

Each run adds a new set of series, labelled by its pod. That's fine for a
daily or hourly cron. One that runs every minute makes 1,440 sets a day: weigh
that against your series budget ([metrics](metrics.md)), and narrow what it
observes with `include` if needed. Keep the `pod` label: dropping it would make
consecutive runs share series, and a run that counts higher than the one
before it would then look like an increase, not a new run.
