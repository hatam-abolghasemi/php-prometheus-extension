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
| Functions with series (`function_categories`) | your own code | your own code | your own code |
| Database, cache and HTTP calls by the function that made them (`caller_categories`) | on | on | on |
| Function calls per entrypoint call | on | on | on |
| Client operations: SQL, Redis, RabbitMQ, Kafka (`queries`) | on, top 10 | on | on |
| Entrypoints | on | Symfony Messenger handlers, Laravel jobs and queued listeners (`App\Jobs\*`, `App\Listeners\*`), or [named](entrypoints.md#named-entrypoints) | commands, [named](entrypoints.md#named-entrypoints): `App\Command\*`, `App\Console\Commands\*` |
| Connections | on | on | on |
| Counts reach the shared counters (`flush_interval`) | each request end, at most 1 s apart | at most 1 s apart | at once (`0`) |
| Idle gauges and slots expire | yes | yes | no (`gauge_expiry = 0`, `slot_idle_expiry = 0`) |
| Exceptions by class (`entrypoint_exceptions`) | on | on | on |
| Calls in progress, stuck handlers (`entrypoint_liveness`) | off | on | |
| Process age, units and memory (`worker_lifecycle`) | on | on | |
| The run: start, end, duration, exit code (`run_metrics`) | | | on |
| Stays up after the work to be scraped (`linger`) | | | at most 45 s, ends at the first scrape after the run (`linger_until_scraped`) |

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
- **`function_categories = other`**, with `entrypoint_label_categories`
  empty: the function series are your own code. Database, cache, HTTP and
  file built-ins are still observed and counted in `php_category_*`, callers,
  clients and connections, but have no `php_function_*` series and take no top
  place. Set `entrypoint_label_categories = db` to see which endpoint calls the
  database, `function_categories = all` for the built-ins' own series.
  `worker` and `cron` set the same two.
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
database, cache, HTTP), entrypoints (calls, time, CPU, memory, last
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

Each handler should be an entrypoint, and `type = worker` already names the
usual ones, with nothing else set: Symfony Messenger handlers (through the
middleware that calls them), and Laravel jobs and queued listeners in
`App\Jobs\*` and `App\Listeners\*` ([presets](entrypoints.md#workers-and-commands)).
A handler elsewhere is named with `entrypoints`; a value written in php.ini
replaces the preset. Then a worker gets:

- `php_entrypoint_memory_retained_bytes_total` per handler: which one leaks;
- [liveness](entrypoints.md#liveness): handlers running now, how long the
  oldest has run (a stuck one shows before it ends), and when each kind last
  finished;
- [lifecycle](configuration.md#worker-lifecycle): the oldest process's age
  and units handled, and the highest memory against `memory_limit`.

## cron: stay up to be scraped

A cron command often finishes in a second, long before Prometheus first
scrapes it. Its listener lives as long as the PHP process, so the process has
to wait after the work: `type = cron` sets `linger = 45`. Prometheus also has
to count each run's counters from 0, which the
[query side](#counting-a-run-from-0) handles.

Symfony Console calls `$this->execute()` by a fixed method name, so a command
is not an entrypoint by its caller: it is named, and `type = cron` names the
usual places (`App\Command\*::execute` and `::__invoke`, Laravel's
`App\Console\Commands\*::handle`). That is all a cron's ini needs:

```ini
; cli/conf.d/99-prometheus.ini, mounted only into the cron's container
extension                    = php_prometheus.so
php_prometheus.enable        = 1
php_prometheus.type          = cron
```

Commands in another namespace: set `php_prometheus.entrypoints` to theirs,
which replaces the preset.

- `extension`: only where the image loads the extension for php-fpm alone
  (`php -m` in the image doesn't list it). Images built with
  `docker-php-ext-enable` load it for every SAPI already.
- `type = cron` sets `function_metrics = 1`, `flush_interval = 0` (every
  count reaches the shared counters at once; with the default, the last
  second of counts would wait for the request end, which comes after the
  linger) and `gauge_expiry = 0`, `slot_idle_expiry = 0` (nothing the run
  produced expires while it waits).
- `entrypoints` (the preset above): the command's run as one entrypoint, with its time, CPU,
  memory and outcome (`status="exception"` when it threw).
- `type = cron` also sets `run_metrics = 1`:

```
php_run_start_time_seconds 1765450800.112
php_run_end_time_seconds 1765450803.904
php_run_duration_seconds 3.792
php_run_exit_code 0
```

  "Did it run" is whether the series exist; "did it succeed" is
  `php_run_exit_code == 0`. The end is taken after the shutdown functions
  ran, so the exit code is final: `exit(n)` gives n, an uncaught exception or
  a fatal error 255. Overlapping and missed runs are Kubernetes' to tell
  (`kube_job_*`, `kube_cronjob_*`).

### The linger

`linger = <seconds>` keeps the listener up that long after the run ended:
the counts are flushed when the script ends, the run's end is recorded, and
the process waits at module shutdown before it exits. The exit code is
unchanged. With `linger_until_scraped` (on with `type = cron`) it does not wait
the whole time: once a scrape that began after the run has been fully written,
it ends, so a cron scraped at its first scrape holds its pod for seconds, not
for `linger`. A run still going is never cut short by a scrape (the wait starts
when it ends), and one nobody scrapes ends at `linger`. Only the CLI lingers, and only the process that started PHP (a
forked child doesn't): a php-fpm reload or a Swoole server stop is never
delayed, whatever the setting says. A shell wrapper (`php …; sleep 45`) does
not work: the listener exits with the last PHP process.

How long: discovery of the new pod, Prometheus applying discovery changes (at
most every 5 seconds), then up to one scrape interval before the first scrape.
About three scrape intervals is safe: 45 seconds, the `cron` default, for
15-second scrapes. Until 1.5.0 this needed `auto_prepend_file` and a
`linger.php`; remove them when upgrading, or the run waits twice.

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
