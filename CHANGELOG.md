# Changelog

## 2.1.3

Fixes from a security and performance review: two ways a PHP 7 worker could
still hang or crash, slow paths that appeared once a table was full, and a
metric to alert on crashes. **Upgrade if you run PHP 7.** No setting changes,
and the number of series stays what it was, plus one per process group.

### Added

- **`php_process_crashes_total`**: PHP processes that died on a signal, the
  crashes `log_errors` writes a line for. One series without labels, `0` from
  the start; not written with `log_errors = 0`
  ([metrics](docs/metrics.md)).
- **Grafana: a Business tab.** Inserts into the tables you choose (orders,
  payments) as events: in the range, per minute, and against the same time a
  week before; a funnel between two entrypoints; time waited, CPU time per
  event, and a What to Fix First table that ranks entrypoints by the total time
  their callers waited, with their failed share and share of the CPU. It needs
  no new metric or setting ([Grafana dashboard](docs/grafana.md)).

### Changed

- **A runaway recursion on PHP 7 ends as a PHP fatal error** (`Maximum call
  stack size reached`) instead of a segmentation fault, so it reaches the
  error log and shutdown functions run. The same on PHP 8.1 and 8.2 with
  `function_hook = execute`; later versions check it themselves. The limit is
  15/16 of `ulimit -s`, over 30,000 calls deep at the usual 8 MB. In a
  thread-safe build only the main thread has the check.
- **Idle connection targets are recycled** once `max_targets` is over 90%
  full, after `slot_idle_expiry`, as functions already were. Before, a burst of
  one-off hosts filled the table until a restart, and every later target
  counted as `target="other"`. There are never more than `max_targets`; a
  target with an open connection keeps its series.
- With every connection of the listener taken, a new one replaces the oldest
  that has not sent its request: idle clients can't keep Prometheus out.

### Fixed

- **A worker could hang at 100% CPU** until `max_execution_time`, or for good
  when that is 0: `memory_limit` reached inside a function the extension calls
  itself (`curl_getinfo()` after a transfer, an error lookup after a failed
  query). PHP 7, and PHP 8 with the `execute` hook.
- **The listener could take minutes to start where the open files limit is
  very high** (`ulimit -n` of a billion in some container runtimes), using a
  whole CPU at every PHP start, commands included. The release builds for
  older PHP versions tried every number; now only open files are closed.
- With the function table full, every notice, warning and exception searched
  all of it: 20 µs each, now 0.2 µs.
- A worker that had seen over about 13,000 functions, library functions
  included, built their names again at each call: up to 5.7 µs, now 0.3 µs. The
  name cache grows to 65,536 entries, only where they are used.
- A process killed at the exact moment it took a table slot left it locked, and
  each search that met it waited 10 ms, until php-fpm was restarted. It is now
  skipped at once and freed.
- `query_fingerprint` (off by default) could show values: elements of
  PostgreSQL arrays, dollar-quoted strings, and what follows a string that ends
  in a backslash.

## 2.1.2

A crash fix for PHP 7, a line in the logs when a PHP process crashes, and a
Grafana dashboard that stays fast with many pods. Calls through `__call` or
`__callStatic`, and through closures over built-in functions, could kill the
PHP process with a segmentation fault. **Upgrade if you run PHP 7**, or PHP 8
with the `execute` hook (`function_hook = execute`, and the default on 8.1.0
to 8.1.2).

### Added

- **`php_prometheus.log_errors`** (default `1`): one line on standard error
  when a PHP process dies on SIGSEGV, SIGBUS, SIGFPE, SIGILL or SIGABRT,
  whatever caused it, with the innermost observed call and the entrypoint. The
  same crash again is a count, every 10 minutes at most
  ([settings](docs/configuration.md#settings)). The exit status, the core dump
  and php-fpm's own log line stay as they are, and a signal something else
  already handles is left alone. Also logged, once each: a process without
  memory for the extension's tables, and a listener that stops. Nothing else
  is logged besides the startup line and the port warnings.

### Changed

- **Grafana: no panel draws a line per pod, target, entrypoint, queue or
  caller without a limit.** The panels that did (per-pod panels on Overview and
  Runtime, liveness, connects, open connections, queues, cache hits) show the
  top 10 of the selected range, and Pod Status the 10 pods with the most
  function time; their titles say so. The values of the lines shown are
  unchanged, and the filters at the top reach the others. The dashboard
  refreshes every 30 s instead of 10 s.
- **Shared memory layout**: the header has the crash records
  (`PP_SHM_VERSION` 15): restart php-fpm after upgrading.

### Fixed

- **A call through `__call` or `__callStatic` of a class outside
  `exclude_paths` crashed the process** (SIGSEGV, a 502 from nginx) on PHP 7
  and on PHP 8 with the `execute` hook. The engine makes a temporary function
  for such a call and frees it during the call; the extension read its name
  afterwards. The temporary function is no longer observed: the call is
  counted once, as the magic method (`App\Proxy::__call`), as on PHP 8
  with the Observer API and as the
  [limits](docs/troubleshooting.md#limits-worth-knowing) say.
- **A call of a closure over an observed built-in**
  (`Closure::fromCallable('file_get_contents')`) crashed the process on
  PHP 7.1 and later with the same hook: the engine clears the frame's
  function during the call.
- A closure whose last reference is its own call was read after it was freed.
  No crash was seen from it. The `execute` hook now keeps what the end of a
  call needs from a function the call can free.

## 2.1.1

A cron no longer waits out its whole linger to be scraped, `php_prometheus_info`
names the framework and the process manager, and `type = worker` and
`type = cron` name the usual handlers and commands as entrypoints, so a cron's
ini is the extension, `enable` and `type`. **Behaviour change for users of
`worker` and `cron`** (see Changed): they get entrypoints they had to name
before, and a cron ends earlier.

### Added

- **`php_prometheus.linger_until_scraped`** (default `0`; `1` with
  `type = cron`): with a `linger`, the process ends as soon as a scrape that
  began after the run has been fully written, instead of after the whole
  linger. `linger` stays the longest it waits (nobody scraping ends it there),
  a run that is still going is never cut short (the wait starts when it ends),
  and the exit code is the run's own. The startup line shows the setting.
- **`php_prometheus_info` labels** `framework`, `framework_version` and
  `process_manager`. The process manager comes from the SAPI (`php-fpm`,
  `apache`, `cli`, `cli-server`, `frankenphp`, `litespeed`, `fastcgi`) and is
  `roadrunner` for a CLI worker with `RR_MODE` set. The framework is the first
  of Drupal, Laravel, CodeIgniter, CakePHP, Laminas, Mezzio, Slim, Yii and
  Symfony whose main class is loaded when a request ends (the class table is
  read, nothing is autoloaded), with its version where it has a version
  constant; both are empty when unknown. It only reports: nothing that is
  measured depends on it. Swoole and OpenSwoole report `cli`.

### Changed

- **Type presets for the unit of work**: `type = worker` sets
  `entrypoint_callers` to the Symfony kernel and the Messenger middleware that
  calls handlers, and `entrypoints` to `App\Jobs\*::handle` and
  `App\Listeners\*::handle`; `type = cron` sets `entrypoints` to
  `App\Command\*::execute`, `App\Command\*::__invoke` and
  `App\Console\Commands\*::handle`. A value written in php.ini replaces them
  (an empty one turns them off). Worker and cron processes whose handlers
  match get entrypoint series without a setting; ones in other namespaces still
  set `entrypoints`. With `type` unset nothing changes.
- **Type `cron`** sets `linger_until_scraped = 1`: a run that is scraped at
  once ends within a scrape, not after `linger = 45`. Set it to `0` to wait
  the whole linger as before.
- **Shared memory layout**: the header has a scrape marker and the framework
  and process manager strings (`PP_SHM_VERSION` 14): restart php-fpm after
  upgrading.
- The one rule now has a third reader of what is loaded, `pp_detect.c`, which
  reports and never chooses ([rules](docs/maintainers/rules.md)).

## 2.1.0

Function series for your own code. With `type` set, built-ins of the database,
cache, HTTP and other categories are still observed and counted in
`php_category_*`, the callers, the clients and the connections, but no longer
get `php_function_*` series of their own and no longer compete for the top
places. **Breaking for users of a type** (see Changed): the per-endpoint
series of database, cache and HTTP functions are gone unless you set
`entrypoint_label_categories` again. With `type` unset nothing changes.

Grafana: every metric the extension exposes now has a panel, and lines no
longer break into dots where a series has nothing in a step.
([Grafana dashboard](docs/grafana.md))

### Added

- **`php_prometheus.function_categories`** (default `all`; `other` with every
  type): the categories whose functions get `php_function_*` series, `all` or
  a comma-separated list of category names (`other` is your own code and
  everything uncategorized). Functions of the other categories are observed
  as before; they are counted in their category's hidden slot, so they spend
  no named slot (`php_prometheus_functions_tracked` drops and `max_functions`
  goes further) and are never a top candidate. A function named by `include`
  or by a `categories` rule keeps its series. An unknown category name warns
  and falls back to `all`.
- **Clients row**: Message Bytes by Queue or Topic
  (`php_client_message_bytes_total`), Redeliveries by Queue
  (`php_client_redeliveries_total`) and Last Operation Duration, Top 10
  Slowest (`php_client_operation_duration_seconds`).
- **Entrypoints tab**: HTTP Requests per Request by Target and New HTTP
  Connections per Request by Target, Top 10
  (`php_entrypoint_http_client_requests_total`).
- **Workers row**: Calls Handled by the Oldest Worker
  (`php_worker_units_handled_max`).
- **Cron Runs row**: a Runs table, one row per component: the last start and
  end (`php_run_start_time_seconds`, `php_run_end_time_seconds`), the runs,
  the failed ones and the longest.
- **The extension itself**: Entrypoint Slots Used and Target Slots Used
  (`php_prometheus_entrypoints_tracked` against `max_entrypoints`,
  `php_prometheus_targets_tracked` against `max_targets`), Left Out of a Full
  Table (`php_prometheus_targets_overflow_total`,
  `php_prometheus_connections_untracked_total`,
  `php_prometheus_entrypoints_untracked_total`), Recycled Slots
  (`php_prometheus_recycled_slots_total`) and Shared Memory
  (`php_prometheus_shm_bytes`).

### Changed

- **Type presets** (breaking for users of a type): `api`, `worker` and `cron`
  set `function_categories = other` and an empty
  `entrypoint_label_categories`. The per-endpoint series of database, cache
  and HTTP functions (`php_function_*` with an `entrypoint` label) are gone;
  set `php_prometheus.entrypoint_label_categories = db,cache,http` (or `db`)
  to restore them, and `php_prometheus.function_categories = all` for the
  built-ins' own series. The category totals, callers, clients, connections,
  entrypoints, errors, gc and autoload metrics are unchanged. With `type`
  unset nothing changes. The startup line shows both settings.
- **Shared memory layout**: the header has one field more
  (`PP_SHM_VERSION` 13): restart php-fpm after upgrading, as for any release
  that changes it.
- **Grafana**: the panel that needs `entrypoint_label_categories` (Time per
  Request by Category) says that every type sets it empty.
- **Operations table**: type and operation are coloured pills (SQL verbs,
  Redis reads and writes, and queue operations each have a colour), a
  target filters the dashboard to it, an empty cell is `–` rather than `0`,
  errors, messages and misses stay dim until they are 1 or more, and time and
  average are wide enough for values like `905.51 ms`.

### Fixed

- Peak and Retained Memory per Request broke into dots: a step with no calls
  divided 0 by 0, and that NaN is a value the zero fill cannot replace. The
  calls must now be above 0, as in the other per-request panels. Handling
  Time per Message had the same division.
- Errors by Kind, Messages by Queue or Topic, Handling Time per Message,
  Entrypoint Calls in Progress, Failed Runs and the per-pod, garbage
  collector, autoload and extension panels draw 0 where their series has
  nothing, like the rest of the dashboard.

## 2.0.0

Clients: every operation the app sends to its databases, caches and brokers,
in one family. SQL queries and transactions (PDO, mysqli, pgsql), Redis
commands (phpredis, Predis), RabbitMQ (the amqp extension, php-amqplib) and
Kafka (rdkafka), each by type, target, operation, resource (a table, a Redis
database, a queue or topic) and caller, with a last-duration gauge like the
function and HTTP ones, failures by kind (a deadlock, a lock wait, a lost
connection, a full queue), cache misses, messages and their bytes, the time
each message takes to handle, and redeliveries. Every client is covered as
soon as the app uses it, and each one can be turned off. The query metrics of
1.x become this family: that rename is why this is 2.0.0.
([clients](docs/clients.md))

### Breaking

- `php_db_queries_total`, `php_db_query_duration_seconds_total` and
  `php_db_query_info` are now `php_client_operations_total`,
  `php_client_operation_duration_seconds_total` and `php_client_query_info`.
- Their `table` label is `resource`. For Redis it is the database number
  (`"0"`), where it was `""`.
- Their `status` is `ok`, `error` or `abort`: `exception` became `error`, which
  also counts a failure reported through the result (`false` from a client in
  silent mode, a Kafka `flush` that timed out).
- Client operations are hooked whether or not their function is observed,
  and every one is timed: `sample_rate` no longer applies to them, and
  `functions` or `app_categories` no longer hide them.
- The Grafana dashboard's Queries row is the Clients row: its panels use the
  new names.

### Added

- **SQL**: transactions as operations of their own
  (`operation="transaction"`, `resource="commit"` or `"rollback"`, from
  begin to end: how long locks were held), and `begin`, `commit` and
  `rollback`; failures by SQLSTATE kind (`deadlock`, `lock_timeout`,
  `timeout`, `connection`, `constraint`, `syntax_or_access`, `data`,
  `resources`); pgsql's `pg_query`, `pg_query_params`, `pg_prepare` and
  `pg_execute`; mysqli's `multi_query` and `execute_query`.
- **Redis**: the database each command runs on; misses of read commands
  (`get`, `hget`, `getex`, `getdel`, `hgetall`), so a cache's hit ratio by the
  function that reads it; Predis (`type="predis"`): every command, pipelines
  and transactions.
- **RabbitMQ**: the amqp extension (`type="amqp"`) and php-amqplib
  (`type="amqplib"`): publish, get, ack, nack, reject, consume, declare, bind,
  purge, delete; messages and bytes per queue or exchange; the handling time
  of each message (`operation="handle"`: from its get to its ack, or a
  consumer callback's time); redeliveries; empty polls (gets without a
  message).
- **Kafka**: the rdkafka extension (`type="rdkafka"`): produce, flush,
  consume (and its empty polls), commit; messages and bytes per topic; the
  handling time between consumes; a `flush` that timed out as an error.
- `php_client_operation_duration_seconds`, the last operation's time per
  series, gone after `gauge_expiry` seconds without one;
  `php_client_messages_total`, `php_client_message_bytes_total`,
  `php_client_misses_total`, `php_client_redeliveries_total` and
  `php_client_errors_total` (by `error`: one short list for every client).
- `php_prometheus.clients` (default `auto`: every client) and
  `php_prometheus.clients_disabled` (default empty): the clients covered;
  one left out is not hooked at all. The startup line shows them and
  `queries`.
- [Clients](docs/clients.md), a page of its own; [decision
  0002](docs/decisions/0002-client-libraries.md), why client libraries may be
  named in the code when frameworks never are.
- The Grafana dashboard's Clients row: an Operations table with messages and
  misses, errors by kind, messages by queue or topic, handling time per
  message and cache hit ratio by caller.
- `bench/clients.sh`: what an operation costs (measured about 110 ns per PDO
  query and 130 ns per Predis command on top of the call, PHP 8.3).
  `tests/integration/clients.sh`: the suite against real Redis, RabbitMQ,
  Kafka, MySQL and PostgreSQL servers in Docker.

### Changed

- The query code is split by client: `pp_client.c` (the engine), `pp_query.c`
  (SQL), `pp_redis.c`, `pp_queue.c`. Function calls that are not operations
  pay nothing for any of it: the check left the observed calls' end.
- Shared memory layout version 12.

### Fixed

- **A connection opened before the process's first observed call was taken
  for its parent's** and dropped from the process's list: its operations had
  no target, and its close was never seen, so `php_connections_open` counted
  it until the process exited. It happened in a script that connects in its
  top-level code, and in a forked worker whose first hooked call is a
  connect. Any hook now registers the process, not only an observed call.
- A test (`045-connections-settings`) connected to ports other tests listen
  on, and failed when they ran at the same time.

## 1.7.0

Lean and clean: each php-fpm worker holds a tenth of the memory it did, the
code is reorganized and pruned, the docs describe the extension as it is,
and maintainer docs explain how to change it. No new collectors; per-call
time is unchanged.

### Changed

- **Memory per worker follows use.** The counts a worker holds between
  flushes (`flush_interval`, on by default) were a full 512-byte copy of
  every slot, allocated at startup; they are now a packed list of the
  counters of the slots it actually counted, without the histogram buckets
  unless a histogram is on. The name cache starts at 1,024 entries and
  doubles as it fills, up to its old size. The connection list and the
  query tables are made at the first connect or query. Measured
  (`bench/memory.sh`, php-fpm, PHP 8.3), private memory per worker: from
  2,888 KiB to 109 KiB for a small app at the defaults, from 3,195 KiB to
  492 KiB for an app calling 2,000 functions with `type = api`.
  ([cost](docs/cost.md#memory))
- The listener is split into `pp_http.c` (the process and HTTP) and
  `pp_scrape.c` (every metric family); duplicated argument helpers are
  merged, and the unused `pp_shm_destroy` is gone.
- [design.md](docs/design.md) describes the extension as it is, without
  the history of how it was approved; corrected series counts in it and in
  [metrics.md](docs/metrics.md).
- [configuration.md](docs/configuration.md): internal limits and knobs
  (`function_hook`, `max_stack`, `max_entrypoints`, `max_targets`,
  `max_queries`, `sample_rate`, `buckets`, `user`, `cpu_min_duration`,
  `flush_interval`, `last_duration`, `slot_idle_expiry`, `zero_series`,
  `app_categories`, `app_constructors`, `entrypoint_cpu`) move to an
  Advanced table. Every setting keeps working, with the same default.
- Shared memory layout version 11.

### Added

- **Maintainer docs**, [docs/maintainers/](docs/maintainers/README.md): an
  architecture tour, the rules every change keeps, checklists for a new
  setting, collector, metric, test and release, the PHP version traps
  already hit, debugging, and a resource ledger with the reason for every
  byte kept. `AGENTS.md` for coding agents.
- `bench/memory.sh`: private and resident memory per php-fpm worker, with
  the extension on and off, and the shared block's size.

### Fixed

- **A label value that wasn't valid UTF-8 made Prometheus reject the whole
  scrape**, for example a function or file name from a Latin-1 source file.
  Each byte that isn't part of a valid UTF-8 sequence is now written as
  U+FFFD; valid names are written as before.
- The size of the entrypoint liveness table in
  [entrypoints](docs/entrypoints.md#liveness) (24 KiB, not 16).
- A link from [runtimes](docs/runtimes.md) to the cron section of workloads.

## 1.6.0

Queries: each database query and Redis command by its shape, its
connection's target and the function of yours that ran it, never its values;
and, when asked, which statement it was.

### Added

- **Queries.** New settings `php_prometheus.queries` (`0`; `1` with any
  type) and `php_prometheus.max_queries` (`512`):
  `php_db_queries_total{type, target, operation, table, caller, status}` and
  `php_db_query_duration_seconds_total`.
  - SQL: the operation is the first keyword, the table the first after
    `FROM`, `INTO` or `UPDATE`, read by a small scanner (comments, strings and
    subqueries skipped, at most 4 KiB). PDO (`query`, `exec`, `prepare` +
    `execute`) and mysqli (`query`, `real_query`, `prepare` + `execute`,
    methods and functions). A prepared statement is read once, at
    `prepare()`.
  - Redis (phpredis): every command of `Redis` and `RedisCluster`, with
    `type="redis"`, the command as `operation` (`get`, `hgetall`, ...) and
    `table=""`; never a key. Client-side methods (connect, options,
    serializers) are not counted.
  - `target` needs `connection_lifetime` (on by default). With
    `function_metrics = top` (the `api` default), only the `function_series`
    shapes with the most time get series of their own, the rest are summed
    with `caller="other"`; over `max_queries`, every label `other`.
  - Measured: +17 ns per prepared execute, +60 ns per direct query.
  ([configuration](docs/configuration.md#queries))
- **Query fingerprint.** New setting `php_prometheus.query_fingerprint`
  (`0`, in every type; needs `queries`): a `query_id` label on both
  `php_db_*` counters, and `php_db_query_info{query_id, statement}` with the
  normalized statement: literals, numbers and placeholders as `?`, lists as
  `(?)`, `VALUES` rows collapsed, comments dropped. No value reaches
  `/metrics`. Statements live in a shared store of `max_queries` entries,
  made only when on; once it is full, `query_id="other"`. SQL run again costs
  one lookup, by the hash PHP keeps in the string; SQL with values written
  into it about 0.3 µs per query. It puts the schema on `/metrics`: protect
  it with `auth_token_file`.
  ([configuration](docs/configuration.md#query-fingerprint))
- **Grafana.** A collapsed Queries row on the Connections tab: a Queries
  table (one row per component, type, target, operation, table and caller,
  with the statement when fingerprinted: queries, time, average and errors),
  Query Time by Table, Queries by Caller and Statement Time (top 10 each).

### Changed

- Every `type` sets `queries = 1`. With `type` unset it stays off.
- The threat analysis in [design](docs/design.md) no longer says the
  function name is the only label.
- Shared memory layout version 10.

## 1.5.0

CLI and long-running processes: a cron run's outcome and the linger in the
extension, workers that are stuck or growing towards their memory limit, and
presets for queue consumers.

### Added

- **Runs.** New setting `php_prometheus.run_metrics` (`0`; `1` with
  `type = cron`, CLI only): `php_run_start_time_seconds`, and once the run
  ended `php_run_end_time_seconds`, `php_run_duration_seconds` and
  `php_run_exit_code`, taken after the shutdown functions, so the exit code
  is final. One process group is one run: no label needed.
- **Linger.** New setting `php_prometheus.linger` (`0`; `45` with
  `type = cron`, CLI only): seconds the process keeps its listener up after
  the run, so Prometheus scrapes its final counts. Replaces the
  `auto_prepend_file` and `linger.php` of earlier versions. Only the process
  that started PHP lingers, and never under php-fpm or other servers.
- **Liveness.** New setting `php_prometheus.entrypoint_liveness` (`0`; `1`
  with `type = worker`): `php_entrypoints_in_progress`,
  `php_entrypoint_oldest_in_progress_seconds` and
  `php_entrypoint_last_end_time_seconds`, per entrypoint over every worker.
  A stuck handler shows while it runs, a consumer that stopped finishing
  work by its last end. A shared table of 1024 calls in progress, made only
  when on; two atomic operations per entrypoint call, none per function
  call. Overflow in `php_prometheus_entrypoints_untracked_total`.
- **Worker lifecycle.** New setting `php_prometheus.worker_lifecycle` (`0`;
  `1` with `api` and `worker`): `php_worker_age_seconds_max`,
  `php_worker_units_handled_max`, `php_worker_memory_bytes_max` and
  `php_memory_limit_bytes`, per process group.
- **Worker presets** ([entrypoints](docs/entrypoints.md#workers-and-commands)):
  Symfony Messenger (callers `HandleMessageMiddleware::handle` and
  `::callHandler`; handlers are named after their method, tested), Laravel
  queues (named `App\Jobs\*::handle`), invokable Symfony Console commands
  (named `App\Command\*::__invoke`).
- **Grafana.** Collapsed rows: Liveness on the Entrypoints tab, Workers and
  Cron Runs on the Runtime tab.

### Changed

- **`type = cron` lingers 45 seconds.** Remove `auto_prepend_file` and
  `linger.php` when upgrading, or the run waits twice. A test or script run
  with `type = cron` sets `linger = 0`.
- The startup line shows `linger`. Shared memory layout version 8.

### Fixed

- **PHP 7.1: functions called through `Closure::fromCallable()` were named
  `{closure}@<file>:<line>`**, since 7.1 has no flag for such closures. They
  are now named after the method they wrap, as on 7.2 and later: Symfony
  Messenger handlers, invokable commands. Their series change name on 7.1.

## 1.4.0

Production scale: function series that are safe to leave on in production,
which of your functions runs the database, cache and HTTP calls, and one
number per entrypoint that shows when a request starts doing much more work.

### Added

- **Top functions.** `php_prometheus.function_metrics` takes a new value,
  `top`, with `php_prometheus.function_series` (default `10`): only the N
  functions with the most own time and the N retaining the most memory get
  `php_function_*` series, at most 2N functions (about 140 series per pod at
  the default), whatever the app does. Every other function is added to its
  category's `name="other"`, so category totals and sums stay exact. The set
  is chosen by the listener at each scrape, on totals since a function's
  slot was claimed, and is sticky: a function stays in while its slot lives,
  so its counters never come and go between scrapes. No cost per call.
  Functions of `entrypoint_label_categories` keep their series.
  ([configuration](docs/configuration.md#top-functions))
- **Callers.** New setting `php_prometheus.caller_categories` (empty;
  `db,cache,http` with any type): calls of those categories are also counted
  by the nearest observed function below them, the app's own code with
  `functions = app`, in `php_caller_calls_total{name, category, caller,
  status}` and `php_caller_duration_seconds_total{name, category, caller}`.
  `caller=""` when nothing observed is below. With `function_metrics = top`,
  only the `function_series` pairs with the most time get series of their
  own; the rest are one `caller="other"` series per function. Over
  `max_functions`, `name="other",caller="other"` per category.
  ([configuration](docs/configuration.md#callers))
- **Function calls per request.**
  `php_entrypoint_function_calls_total{entrypoint}`: observed function calls
  made during each entrypoint call, nested ones included. Divided by
  `php_entrypoint_calls_total` it is calls per request, which jumps when a
  deploy adds a loop or an N+1. One series per entrypoint, on with
  entrypoints.
- **Grafana.** The Entrypoints table gets a calls / req column and the tab a
  Function Calls per Request, Top 10 panel; the Functions tab gets Database,
  Cache and HTTP Time by Caller and Calls by Caller (top 10 each).

### Changed

- **`type = api` sets `function_metrics = top`**, so APIs get bounded
  function series with no setting. `worker` and `cron` keep the full `1`.
  Every type sets `caller_categories = db,cache,http`. With `type` unset,
  both stay off.
- **The slot `kind` is 16 bits wide** (it was a byte, with one bit left).
  Internal: the shared memory layout is version 7.
- The startup line shows `function_metrics=top (N)` and
  `caller_categories`.
- An unknown name in `entrypoint_label_categories` now warns with "the
  setting is off", the wording `caller_categories` shares.

## 1.3.0

Workload types: one setting says whether a process is an API, a worker or a
cron, and the extension turns on what suits it. Workers and crons get
entrypoints of their own, and every type learns which exceptions fail its
units of work and which of them leak memory.

### Added

- **Workload types.** New setting `php_prometheus.type`: `api`, `worker` or
  `cron` (empty by default). Each type sets the defaults that suit that kind
  of process:
  - `api`: `entrypoint_exceptions = 1`, otherwise today's defaults;
  - `worker`: also `function_metrics = 1`;
  - `cron`: also `flush_interval = 0`, `gauge_expiry = 0` and
    `slot_idle_expiry = 0`, the cron settings [workloads](docs/workloads.md)
    listed until now.

  A setting written in php.ini (or with `-d`) always wins, even when written
  with the built-in value. With `type` unset nothing changes. `ini_get()` and
  `phpinfo()` show the values in use, the startup line marks them `(type)` and
  now also shows `type`, `flush_interval`, `gauge_expiry`, `slot_idle_expiry`
  and `entrypoints`, and `php_prometheus_info` gets a `type` label.
- **Named entrypoints.** New setting `php_prometheus.entrypoints` (empty by
  default): comma-separated globs on display names, like
  `App\Command\*::execute`. A matching function is an entrypoint whoever
  calls it, with the same series, `max_entrypoints` table and nesting as the
  callers' entrypoints, also when it is outside the app's code. Symfony
  Console commands, which `Command::run()` calls by a fixed name, can now be
  entrypoints. Decided once per function in the name cache: no cost per call.
  `entrypoints = *` warns at startup.
- **Exceptions per entrypoint.** New setting
  `php_prometheus.entrypoint_exceptions` (`0`; `1` with any type):
  `php_entrypoint_exceptions_total{entrypoint, class}` counts the class of the
  exception that escaped an entrypoint's call. Exceptions caught inside the
  call don't count. Classes share the `max_functions` table with errors per
  entrypoint, so no new table and no new slot kind.
- **Entrypoint retained memory.** `php_entrypoint_memory_retained_bytes_total`:
  heap usage at the end of each entrypoint call minus at its start, when it
  grew, as functions already have. In workers and under Octane, the handler
  whose value stays above 0 per call is the one that leaks. On with
  `collect_memory`, like the peak.
- **Grafana: exceptions by class, and memory per request.** The Entrypoints
  tab gets Exceptions per Entrypoint by Class, Peak Memory per Request and
  Retained Memory per Request (top 10 each). Pod Status shows each pod's
  `type`.

### Changed

- **[Workloads](docs/workloads.md) is rewritten around the three types.** Each
  workload's ini file shrinks to `enable` and `type`; the cron's adds
  `entrypoints` for its command, and the linger lines until the linger moves
  into the extension. [Entrypoints](docs/entrypoints.md) describes named
  entrypoints and exceptions per entrypoint, and [PromQL
  starters](docs/promql.md) has queries for leaking handlers and exception
  classes.

## 1.2.3

### Fixed

- **php-fpm workers crashed (SIGSEGV) on `new` with arguments on a class
  without a constructor**, with the execute function hook (always on PHP 7,
  and on PHP 8 with `function_hook = execute`) and on 8.0 and 8.1 with the
  observer hook. The engine runs a nameless dummy function
  (`zend_pass_function`) there to free the arguments, and the internal-function
  hook read its missing name. Every request that took such a path crashed its
  worker, so nginx answered 502 and the pod failed its probes without logging
  an error. A CLI run passes unless its own code does this. Nameless internal
  calls are now passed through unobserved, as nameless user code already was.

## 1.2.2

### Changed

- **Breaking: a series per function is off by default, for APIs.** New
  setting `php_prometheus.function_metrics` (default `0`). Off, calls are
  still observed and counted in their category (`php_category_*`), and the
  database, cache and HTTP functions labelled by entrypoint
  (`entrypoint_label_categories`) keep their series; every other function has
  none, and `name="other"` and `php_prometheus_overflow_calls_total` are not
  written. Entrypoints, errors and connections are unchanged. Set
  `php_prometheus.function_metrics = 1` for queue consumers and crons, or
  anywhere you want function series back as before. Calls cost the same
  either way: this saves series, not CPU (`exclude = *` saves both, and drops
  the categories). Like 1.2.1, this changes a default within 1.x, against
  [stability](docs/stability.md)'s promise, because nobody runs the extension
  yet.
- **Grafana: per-pod panels in collapsed rows.** Pod Status and the per-pod
  charts of Overview and Runtime moved to collapsed "Per pod" rows. Pod Status
  shows the component and no longer the namespace.

### Added

- **Crons without a Pushgateway.** [Workloads](docs/workloads.md) describes
  how a one-shot command is kept up after its work until Prometheus scrapes it
  (a shutdown function from `auto_prepend_file`, run after every other one,
  whatever the outcome, exit code kept) and how queries count each run from 0:
  a series that did not exist when the window started counts at its whole
  value, `(max_over_time(x[w]) unless x offset w) or increase(x[w])`. Also what
  to turn on per workload: function series off for APIs (the new default), on
  for queue consumers and crons.
- **Grafana: every counter panel counts new series from 0**, with the rule
  above: cron runs show on every tab, and a function first called in a
  long-running process counts from its first call. Each counter query reads
  its series three times instead of once.
- **Grafana: tables per component.** Functions, Entrypoints, Connection Targets
  and Categories have one row per component, coloured by workload kind
  (Deployment, CronJob, StatefulSet, DaemonSet or Job), both read from the pod
  name. Columns are styled by meaning: pills for categories, client types and
  versions, thresholds for durations and memory, gauges for shares.

### Fixed

- **Grafana: Component filters every panel.** Panels filtered on Pod only, so
  with Pod set to All a chosen component changed nothing, and the component
  list missed pods whose names didn't fit its pattern. Every query now also
  matches the pod name against the components plus a pod suffix, which keeps
  component `api` from matching pods of `api-worker`.

## 1.2.1

### Changed

- **Breaking: off until `php_prometheus.enable = 1`, and defaults for a
  typical app.** Loading the extension no longer turns it on: set
  `php_prometheus.enable = 1` where you want metrics (php-fpm's ini, not the
  CLI's), and that one line is enough. Every other default now fits a
  Symfony app scraped in a container, and each can still be overridden:
  `listen = 0.0.0.0:9970` (was `127.0.0.1:9970`; on a host reachable from
  outside, set `127.0.0.1` or `auth_token_file`),
  `exclude_paths = */vendor/*,*/var/cache/*`,
  `entrypoint_callers = "Symfony\Component\HttpKernel\HttpKernel::handleRaw"`
  (set it empty, or to Laravel's, for other apps),
  `entrypoint_label_categories = db,cache,http`, `entrypoint_errors = 1`,
  `entrypoint_connections = 1`, `connection_lifetime = 1`,
  `collect_cpu = 1` (only for functions averaging `cpu_min_duration`, 1 ms),
  `max_functions = 4096` (was 1024: a framework app
  ran about 900 of its own functions within an hour on staging) and
  `slot_idle_expiry = 300` (was 3600). Constructors of your code stay
  unobserved (`app_constructors = 0`): their time already counts in the
  function that ran `new`. This changes defaults within 1.x,
  against [stability](docs/stability.md)'s promise; it ships as 1.2.1 because
  nobody runs the extension yet. If you do, add `php_prometheus.enable = 1`
  before upgrading.
- **Grafana: 0 where a series has no value, "Needs php_prometheus.…" only
  when nothing is there.** Series go away when idle, so lines broke into
  pieces and panels showed the "Needs …" text even with the setting on. Time
  series panels now draw 0 for every series seen in the time range, at the
  points where it has no value (no calls, so nothing per call; an empty
  percentile window), and lines are not connected across gaps. Top 10 panels
  pick their 10 once, over the whole range (`@ end()`, Prometheus 2.33+ or
  Mimir), instead of again at every point, so a series no longer drops out
  and back. A panel shows its text (or "0") only when no series was seen in
  the range, which for a "Needs …" panel means its setting is off. Stat
  panels show 0 when the metric they need was seen in the range. The
  duration heatmap and the per-pod panels are unchanged.

## 1.2.0

### Added

- **`php_prometheus.entrypoint_connections`: connections by entrypoint** (off
  by default, with `entrypoint_callers` set). Which endpoint opens which
  connections, and what that costs it:
  `php_entrypoint_connections_opened_total{entrypoint,type,target,persistent,status}`,
  `php_entrypoint_connection_connect_seconds_total` and
  `php_entrypoint_http_client_requests_total{entrypoint,target,connection}`,
  `entrypoint=""` outside any. New metrics rather than a label on the
  per-target ones, so existing queries keep their series. The pairs share
  the `max_targets` table, so they never crowd out functions; when it is
  full, the per-target series still count. Connects only: nothing on
  ordinary calls.
- **curl in `connection_lifetime`:** `php_connections_open{type="http"}` and
  its age now count the connections a live curl handle (the easy handle, or
  the multi handle) can still reuse, by target. libcurl never reports a
  close, so a connection stops counting when its handle is freed, after 118 s
  idle (libcurl's default reuse limit), or when the same easy handle has to
  connect again (the cached one was dead). On PHP 8.5+ with libcurl 8.2+,
  `CURLINFO_CONN_ID` makes it exact per connection; before, a new connect
  adds one and at most 5 count per handle and target (libcurl's default
  cache). `curl_setopt()` is not hooked: handles with other limits are
  counted with the defaults.
- **Grafana:** connects and connect time per request by entrypoint and target
  on the Entrypoints tab.

## 1.1.0

### Added

- **`php_prometheus.connection_lifetime`: open connections and their age**
  (off by default). `php_connections_open{type,target,persistent}` counts
  successful connects whose object (PDO, mysqli, Redis, AMQPConnection, a
  Swoole client) or resource still exists and was not closed, and
  `php_connection_age_seconds_max` gives the oldest one's age: a growing count
  is a leak, an age past the server's idle timeout a connection that will
  fail. Meant for runtimes where connections outlive a request (Swoole,
  RoadRunner, Octane, FrankenPHP's worker mode). Closing is not hooked, which
  would mean swapping other extensions' object handlers: each worker checks
  the objects it holds against PHP's object store at each request end and
  once a second in workers whose request never ends; explicit closes
  (`mysqli::close`, `Redis::close`, `pg_close`, `socket_close`, ...) count at
  once, and the listener frees the entries of workers that died. Up to 4096
  open connections per process group (64 KiB of shared memory, only with the
  setting on) and 256 per thread; beyond them,
  `php_prometheus_connections_untracked_total`.
- **`php_prometheus.entrypoint_errors`: errors by entrypoint** (off by
  default, with `entrypoint_callers` set). `php_entrypoint_errors_total
  {entrypoint,level}` counts each error by the entrypoint whose call raised
  it, `""` outside any: which endpoint emits the deprecations. A new metric
  rather than a label on `php_errors_total`, so existing queries keep their
  series.
- **Grafana:** open connections and the oldest connection's age on the
  Connections tab, errors per entrypoint on the Entrypoints tab.

### Changed

- **`function_hook = auto` picks `execute` when Swoole runs without
  `swoole.enable_fiber_mock = On`, and warns at startup.** Without it the
  Observer API loses calls under coroutines and can crash at request end; the
  `execute` hook keeps no engine-side chain. The JIT turns itself off with
  it, so turning the Swoole setting on is still the better fix. Nothing
  changes for Swoole with the setting on, or without Swoole.
- **The README is short**; the details moved to pages under `docs/`
  (install, configuration, entrypoints, connections, metrics, PromQL,
  Grafana, runtimes, troubleshooting, stability).
- **CI:** FrankenPHP's worker mode also runs with `flush_interval` on, and
  Swoole's coroutine test also runs without `swoole.enable_fiber_mock`.

## 1.0.0

The first stable release: metric names, labels, settings and defaults now
follow semantic versioning (README, "Stability"). Three changes come first,
because after this release they would need 2.0.0.

### Breaking

- **The curl metrics are named for what they count: outbound transfers.**
  `php_http_requests_total` is now `php_http_client_requests_total` and
  `php_http_phase_seconds_total` is `php_http_client_phase_seconds_total`.
  Labels and values are unchanged. The old names read as the application's
  incoming HTTP requests.
- **The size metrics are named for what they count: sizes, not bytes.**
  `php_function_input_bytes_total` is now `php_function_input_size_total` and
  `php_function_output_bytes_total` is `php_function_output_size_total`. A
  string counts its length, an array its element count, other types 0, as
  before.
- **`flush_interval` is on by default (1000).** Each worker adds up its counts
  privately and adds them to the shared counters at each request end, and at
  most a second apart in workers whose requests never end. Under php-fpm,
  Apache and classic FrankenPHP a scrape shows the same as before, and calls
  are cheaper: on a 2-CPU VM, 99 ns per call with one worker against 129, and
  140 against 402 with two workers on the same function. Swoole, RoadRunner,
  FrankenPHP's worker mode and long CLI scripts show counts up to a second
  late, and an idle worker's last counts wait for its next call:
  `php_prometheus.flush_interval = 0` gives the 0.x behaviour.

### Fixed

- **A forked child that made no observed call added its parent's held
  counts again at its request end** (`flush_interval` on, 0.5.0). Request and
  thread end now compare the pid the counts belong to with the process's own,
  and the hot path still makes no syscall: it relies on WIPEONFORK to drop the
  inherited copy at the child's first call, and compares pids only on kernels
  without it (before 4.14).

### Changed

- **Grafana: the HTTP panels and the size panels** query the new names.
- **CI:** the php-fpm integration test runs at the default and a second time
  with `flush_interval = 0`; FrankenPHP's classic mode runs at the default.
- **`package.xml`: stability `stable`.**

## 0.5.0

### Added

- **`php_prometheus.flush_interval`: per-worker accumulation, against
  contention between workers.** Every worker adds to the same counters of a
  function, so with several busy workers on several cores the counters' cache
  line moves between cores on every call. Measured on a 2-CPU VM
  (`bench/contention.sh`): one worker paid 129 ns per call, two workers on the
  same function 402 ns each; under php-fpm (`bench/contention-fpm.sh`, two
  workers, a request making 5,000 calls of one function) p50 was 1.8 to
  2.2 ms against 0.1 ms without the extension. With `flush_interval = 1000`
  each worker (each thread under ZTS) adds to a private copy with plain adds,
  holds the last-value gauge there too, and adds the copy to the shared
  counters at each request end and at most `flush_interval` ms apart in
  workers whose requests never end: two workers then paid 140 ns per call,
  and the php-fpm p50 was 0.5 to 0.7 ms. Off by default (`0`, the 0.4
  behaviour). With it on, a long-running worker's counts reach a scrape up to
  one interval late, an idle one's last counts wait for its next call, and a
  worker killed mid-request loses that request's counts. A recycled slot
  never receives another function's held counts, and a fork's child drops
  the copy it inherited instead of adding its parent's counts again.
  Connects and curl transfers are still counted directly.
- **`bench/contention.sh` and `bench/contention-fpm.sh`**: ns per call with N
  forked workers, and p50, p99 and worker CPU per request under php-fpm, each
  with `flush_interval` off and on.

### Changed

- **`bench/app/app.php` runs on PHP 7.3 and 7.4**: `strncmp` and `strpos`
  instead of `str_starts_with` and `str_contains`.
- **CI runs the php-fpm integration test a second time with
  `flush_interval = 1000`**, on every PHP version of the matrix.

## 0.4.1

### Fixed

- **CPU time could exceed the duration, so "waiting" came out negative.**
  The thread CPU clock was read before the wall clock at the start of a call
  and after it at the end, so CPU time also counted the clock syscalls and
  the bookkeeping around them (`outcome()`, the memory reading, the
  function's lookup): about 4 to 7 µs per call, a constant, not noise. On
  short functions and on entrypoints `duration - cpu` went below 0, about
  -4 µs per call on a Symfony probe. The CPU clock is now read inside the
  wall clock window (last at the start, first at the end) and capped at the
  duration, for functions (`collect_cpu`) and entrypoints (`entrypoint_cpu`).
  Real waits (a database connect) were short by the same few µs. A
  call that is both an entrypoint and a measured function now reads the CPU
  clock once at its end instead of twice.

### Added

- **A startup warning for an `entrypoint_callers` or
  `entrypoint_passthrough` glob of only wildcards** (`*`, `*::*`). As a
  dispatcher it makes every function called through a callable an
  entrypoint: event listeners, container factories, autoloaders and the
  error handler (87 entrypoints on a one-route Symfony app), each with two
  CPU clock syscalls. The setting is kept as given; the warning names the
  README's presets.
- **Grafana: a Component filter**, the Deployment, StatefulSet, DaemonSet or
  CronJob, read from the pod name (no kube-state-metrics needed). Pod lists
  the selected components' pods, matched exactly, so `api` does not take
  `api-worker`'s pods.
- **Grafana: filters on their own tab.** The top bar keeps cluster,
  namespace, component and pod; category and function are on Functions and
  Resources, category on Categories, entrypoint on Entrypoints, and a new
  client type filter with target on Connections. Overview and Runtime use
  the top bar only.
- **Grafana: calls / request** in the Functions table (calls divided by
  entrypoint calls in the range: "4 errors handled per request" instead of
  "362"), **time per request by category** for each entrypoint (with
  `entrypoint_label_categories`), and percentile panels for entrypoints
  (`entrypoint_histogram`) and connect time (`connection_histogram`).

### Changed

- **Grafana: Namespace is a single value**, without All.
- **Grafana: Top N removed**; top panels show 10.
- **Grafana: Memory Left Behind is now Peak Memory per Request**, from the
  entrypoint. Retained memory nests (a controller, its service and the query
  under it count the same bytes), so its sum over functions counted one
  allocation once per level.
- **Grafana: Pod Status** calls and time per second use the same window as
  the stats above it, not the average over the range (a pod that lived for
  part of the range showed 1.3 calls/s next to 5.1).
- **Grafana: Working and Waiting** are clamped to 0 to 100% for data from
  versions before this one.

## 0.4.0

### Added

- **Connections: which databases, caches, brokers and HTTP hosts the app
  connects to.** On by default (`php_prometheus.connections`). Connect calls
  of PDO, mysqli, pgsql, phpredis, amqp, sockets and streams (Predis,
  php-amqplib and other pure-PHP clients) and Swoole's coroutine clients give
  `php_connections_opened_total{type,target,persistent,status}` and the
  connect time, `php_connection_connect_seconds_total` and the last-value
  gauge `php_connection_connect_seconds`. The target is read from the connect
  call's own arguments, before DNS: `host:port`, `unix:<path>` or `localhost`,
  never user, password, database, path or query. Under php-fpm this is the
  connect rate the database sees; with persistent connections, Octane or
  Swoole a spike is a reconnect storm. Connect calls are hooked whether or
  not they are observed as functions, and cost nothing on any other call:
  about 1 µs per connect against 12 µs for a local TCP connect.
- **curl: new versus reused connections, and where a request's time goes.**
  After each transfer (`curl_exec`, and each handle `curl_multi_info_read`
  returns), `php_http_requests_total{target,connection}` (`new` or `reused`:
  all `new` means keep-alive isn't working) and
  `php_http_phase_seconds_total{target,phase}` for `dns`, `connect`, `tls`
  and `ttfb`, from libcurl's own numbers. The target is
  `scheme://host:port` of the effective URL. A transfer that fails to resolve,
  connect or finish its TLS handshake is a failed connect of type `http`.
- **`php_prometheus.max_targets`** (256, 16 to 4096) and
  **`php_prometheus.connection_targets`** (globs, empty: all): targets have
  their own table, so curl to user-controlled hosts can't grow the series
  without limit; beyond it, or outside the allowlist, `target="other"`.
  `php_prometheus_targets_tracked`, `php_prometheus_max_targets` and
  `php_prometheus_targets_overflow_total`.
  **`php_prometheus.connection_histogram`** (off) adds
  `php_connection_connect_seconds_histogram`.
- **`php_function_cpu_calls_total`** with `collect_cpu`: the calls whose CPU
  time was read. Divide `php_function_cpu_seconds_total` by it.
- **Grafana: a Connections tab** and a Target filter: a table of targets with
  connects, failed connects, average and last connect time, and connects per
  second, failed connects, connect time, the share of new HTTP connections
  and HTTP time per request by phase.
- **`bench/connections.sh`**, and a `collect_cpu` row with
  `cpu_min_duration=0` in `bench/run.sh`.
- **Tests**: socket connects (TCP, unix, persistent, refused), targets read
  from PDO DSNs without credentials, curl transfers (new, reused,
  `curl_multi`, failed), `connection_targets` and `max_targets` overflow,
  connections off, `cpu_min_duration`, and interleaved coroutine connects
  under Swoole.

### Changed

- **`collect_cpu` reads the CPU clock only for functions that average
  `php_prometheus.cpu_min_duration`** (new, default `0.001` seconds). The
  clock costs two syscalls, about 350 ns: under 0.05% of a 1 ms function, but
  most of a 2 µs helper in a loop. On a workload of fast functions,
  `collect_cpu` now adds nothing (it added about 350 ns per call). A
  function's first call, and a function that has no timed call long enough
  yet, gets no CPU time; functions of `entrypoint_label_categories` are
  measured on every timed call. If you relied on CPU time of fast
  functions, set `cpu_min_duration = 0` for 0.3.0's behaviour.
- The Grafana panels comparing CPU and wall time (Working, Waiting, Waiting
  Time per Function) count only functions whose CPU is measured.
- The shared block is 140 KiB larger at default settings (692 KiB): the
  target table, and hidden `target="other"` slots.

## 0.3.0

### Added

- **Entrypoints: metrics per controller, or any other entry function.**
  Function metrics say which code is slow; entrypoint metrics say which
  endpoint, as the application sees it. Name the dispatchers in
  `php_prometheus.entrypoint_callers` (off while empty); a function one of them
  calls through a callable is an entrypoint, and gets
  `php_entrypoint_calls_total{entrypoint,status}`,
  `php_entrypoint_duration_seconds_total`, the last-value gauge
  `php_entrypoint_duration_seconds`, `php_entrypoint_memory_peak_bytes_total`
  and, with `php_prometheus.entrypoint_histogram`,
  `php_entrypoint_duration_seconds_histogram`. They are always inclusive
  (everything the entrypoint called, whatever `mode` is), and every call is
  timed, whatever `sample_rate` is. Internal frames (`call_user_func_array`)
  and frames matching `php_prometheus.entrypoint_passthrough` (Laravel's
  `callAction`) are skipped looking for the caller. A call counts only when the
  dispatcher makes it through a callable decided at runtime
  (`$controller(...$args)`, `call_user_func_array()`,
  `$controller->{$method}()`), so a kernel's own helpers, events and
  constructors are not entrypoints. A controller outside the app's code
  (Symfony's `ErrorController`) is an entrypoint too, without function series.
  The README has presets for Symfony 2.8 to 7.4 and Laravel 5.1 to 12; nothing
  in the extension knows a framework. Checked on a Symfony 6.4 application
  under php-fpm, with debug mode on and off and both function hooks.
- **CPU time per entrypoint** (`php_prometheus.entrypoint_cpu`, on with
  entrypoints): `php_entrypoint_cpu_seconds_total`, two clock reads per
  request instead of two per call, so per-function CPU (`collect_cpu`) can
  stay off. Duration minus CPU is time spent waiting, per endpoint. Under
  coroutines it is an upper bound.
- **`php_prometheus.entrypoint_label_categories`**: functions of the listed
  categories (`db,cache,http`) get an `entrypoint` label, `""` outside any
  entrypoint: which endpoint calls the database, without traces. One series
  per function and entrypoint, within `max_functions`.
- **`php_prometheus.max_entrypoints`** (256, 16 to 4096): entrypoints have
  their own table, so functions over `max_functions` never take their place;
  beyond it they are counted as `entrypoint="other"`. With entrypoints on,
  `php_prometheus_entrypoints_tracked` and `php_prometheus_max_entrypoints`.
- **Grafana: an Entrypoints tab** and an Entrypoint filter: a table of calls,
  inclusive time, time, CPU and waiting per call, exceptions, aborts and
  memory, and the busiest, most called, slowest and most waiting entrypoints
  over time.
- **`bench/entrypoints.sh`**, and two rows in `bench/run.sh`: about 8 ns more
  per observed call with `entrypoint_callers` set, and per request about
  0.1 µs per entrypoint plus 0.4 µs for its CPU time (PHP 8.3, 2 CPUs).
- **Tests**: entrypoints through internal frames, passthroughs and dynamic
  method names, a dispatcher's own calls left out, sub-requests, closures,
  controllers outside the app's code in leaf mode, labels, the entrypoint
  table overflowing while the function table is full, and the feature off.

## 0.2.4

### Fixed

- **Every php-fpm worker crashed (SIGSEGV) on PHP 8.1.0 to 8.1.2 when a
  framework built its container at runtime**, for example Symfony in debug
  mode without a warmed cache: every request returned 502, while the same
  image with `APP_DEBUG=0` worked. The cause is in the engine
  ([php-src #81430](https://bugs.php.net/bug.php?id=81430), fixed in 8.1.3):
  `ReflectionAttribute::newInstance()` runs an attribute's constructor
  through a call frame built on the C stack, and the Observer API reads it
  when an observed call ends, or after a fatal error. Any extension with an
  observer triggers it; frameworks instantiate attributes while compiling
  their container. Ubuntu 22.04 ships 8.1.2. On 8.1.0 to 8.1.2 the extension
  now uses its `zend_execute_ex` backend, the one PHP 7 uses, and never
  registers an observer there. Reproduced with a Symfony 6.4 application
  under php-fpm on 8.1.2; regression tests run on 8.1.2 in CI.
- **PHP 7 builds could crash with many live generators.** The
  `zend_execute_ex` wrapper read a generator's return slot, which holds the
  Generator object, as a value, so its type came from the object's handle
  number. With output sizes on (the default), a handle whose low byte looked
  like a string or an array dereferenced garbage. Generator resumes no longer
  read it. Found while testing the `execute` backend on PHP 8.
- **`php-fpm -m`, `-i`, `-t` and short CLI commands printed "cannot listen on
  port 9970 (errno 98)"** when php-fpm already held the port. The listener
  now retries quietly for 30 seconds (a reload's old listener lets go within
  seconds), then warns once, naming errno 98 as a port held by another
  process, and backs off from 1 to 30 seconds. The application runs the same
  with or without a listener.
- **`php_prometheus_info`'s `php_version` was the version of the headers the
  `.so` was built with**, not of the PHP running it: a release `.so` built on
  8.1.31 reported 8.1.31 on 8.1.2. It now reports the running engine's.

### Added

- **`php_prometheus.function_hook`** (`auto`, the default, `observer` or
  `execute`): how calls are seen. `auto` uses the Observer API on PHP 8,
  except on 8.1.0 to 8.1.2, and the `zend_execute_ex` backend on PHP 7.
  Distribution packages with the engine fix backported still report 8.1.2
  (Ubuntu's `8.1.2-1ubuntu2.15` and later): set `observer` there for the
  faster hook. On 8.1.0 to 8.1.2, opcache's JIT turns itself off with a
  startup warning where it is configured (off by default on 8.1).
- **One startup line with the effective settings**, written by the listener
  to the group's standard error once the group has lived 10 seconds: the
  version, the running PHP, the function hook and why it was chosen,
  `listen`, `functions`, `mode`, `exclude_paths`, `max_functions` and
  `max_stack`, each marked when it is the default. Commands that only inspect
  PHP end before it and print nothing.
- **`function_hook` label on `php_prometheus_info`**, and a hook column in
  the Grafana dashboard's Pod Status table.
- **README: "If PHP crashes"**: what to collect, how to get a backtrace from
  a container, which checks to try first.
- **Tests**: attribute instantiation with and without a fatal error inside
  the constructor, the `execute` backend with generators, invalid
  `function_hook`, `max_functions` and `max_stack` values, the smallest
  limits, and a php-fpm case where workers hit `memory_limit`, `exit()` deep
  in a call stack and an attribute constructor, then serve normal requests.
  CI runs the suite with `function_hook = execute` on every PHP 8 version, in
  the sanitizer job too, and adds PHP 8.1.2 to the test and php-fpm jobs.

### Release workflow

- **Older tags can be released again.** Running the release for an existing
  tag (Actions -> Release -> Run workflow, from `main`) now builds the tag's
  source with `main`'s build script, so the fixes for the retired Debian
  images reach tags made before them, and builds only the PHP versions that
  tag's own `release.yml` lists (0.1.0 has no 7.0 to 7.3 builds). This is
  how 0.1.0, 0.2.0 and 0.2.1, whose builds failed, were published.
- **Only the newest tag is marked Latest.** The release passed `--latest`
  for every tag, so republishing an older one took the badge from the
  newest; it is now set only when the tag is the highest `vX.Y.Z`.

### Documentation

- **What it costs, in one place** (`docs/cost.md`, new): how the extension
  differs from a profiler, the cost per call of the base hook and of each
  collector, what that means per request, PHP 7 against PHP 8, and the
  settings that make it cheaper. Measured numbers come from `bench/`; the
  rest, contention included, is marked as an estimate until it is measured.
- **The design document caught up with PHP 7 support.** Its status line and
  target still said 0.0.6 and PHP 8.1 to 8.6, the CI matrix in its repository
  section listed 8.x only, and the change table said the `execute_ex` backend
  was dropped without saying it came back for 7.0 to 7.4.
- **The hot-path cost in the design is the measured one**, about 115 ns per
  observed call at the defaults from `bench/`, instead of the 60 to 90 ns
  estimate written before the benchmark existed.
- **The `install.sh` example pins 0.2.4** instead of 0.0.5, which has no
  PHP 7 builds.

## 0.2.3

### Fixed

- **`php_prometheus_workers` was 0 on builds from PHP 7.0's images.** A
  process puts itself in the pid table at its first call, found through a
  page the kernel zeroes in each forked child (`MADV_WIPEONFORK`, Linux 4.14).
  Debian stretch's glibc 2.24 headers don't define that flag, so builds from
  the php:7.0 images (the released 7.0 `.so` files included) used the
  fallback, which only checked the pid every 65536 calls: a php-fpm worker
  serving short requests was never counted. The flag is now defined when the
  headers lack it, and the fallback (kernels older than 4.14) also checks the
  pid at each request start, so a worker is counted from its first request.
  Calls, durations and every other series were not affected. Found by the
  php-fpm 7.0 CI job.

## 0.2.2

The first published release with PHP 7 builds: 0.1.0, 0.2.0 and 0.2.1 were
tagged, but their releases failed to build on the Debian-based PHP 7 images
and were never published. Everything in them is in this release; their
sections in [CHANGELOG.md](CHANGELOG.md) have the details:

- **PHP 7.0 to 7.4**, NTS and ZTS, glibc and musl, amd64 and arm64, through a
  `zend_execute_ex` backend chosen at build time; 8.x builds are unchanged.
  The differences from PHP 8 are in the README under "PHP 7".
- The Grafana dashboard imports again: its data source variable lacked the
  text and value the v2 schema requires.
- The build script installs its tools on the retired Debian releases the
  PHP 7 images are built on (0.2.1).

### Fixed

- **CI and the release failed on PHP 7.0's images** (Debian stretch): the
  archive's stretch signatures are by keys that expired in the image or that
  it doesn't have, so apt refused the packages as unauthenticated. CI now
  installs `debian-archive-keyring` on the runner, from Ubuntu's verified
  repositories, and mounts it read-only into the container, where the build
  script trusts those keys for archive.debian.org only. Packages are never
  installed unauthenticated.
- The php-fpm CI job installed `procps` before the build script had repaired
  the package sources of retired Debian releases; it now does so after.

## 0.2.1

Tagged but never published: its release still failed on PHP 7.0 (see
0.2.2).

### Fixed

- **CI and the release failed on every Debian-based PHP 7 image**, with
  apt-get exiting 100. Debian has retired the releases those images are
  built on: bullseye's index still lists security updates whose files are
  gone (404), and stretch and buster are only on archive.debian.org. The
  build script now tries the image's own package sources, then the release's
  main repository alone, then archive.debian.org, and says which it used.
  PHP 8 images are unaffected: their first try succeeds.

## 0.2.0

Every PHP 7: 7.0, 7.1, 7.2 and 7.3 join 7.4, through the same `zend_execute_ex`
backend. 8.x builds are unchanged.

### Added

- **PHP 7.0 to 7.3**, NTS and ZTS, glibc and musl, amd64 and arm64, with
  prebuilt `.so` files in the release and CI jobs, php-fpm on 7.0 included.
  The differences from PHP 8 are 7.4's, in the README under "PHP 7", plus one:
  before 7.2, a closure made by `Closure::fromCallable()` is named like any
  closure, by its file and line.
- The tests run on PHP 7.0: no arrow functions, typed properties or nullable
  types in them, `list()` instead of `[]` destructuring.

### Fixed

- On PHP 7.0 to 7.3, anonymous classes would have been named after a memory
  address that differs between processes, so every php-fpm worker would have
  written its own series for the same class. They are named
  `class@anonymous@<file>:<line>`, as on 7.4 and 8.x.

## 0.1.0

PHP 7.4 support, for applications that can't move to PHP 8 yet. PHP 7.4 has
no Observer API, so this release adds a second way to hook calls, chosen when
the extension is built: 8.x builds are unchanged.

### Added

- **PHP 7.4**, NTS and ZTS, glibc and musl, with prebuilt `.so` files in the
  release. User functions are hooked by wrapping `zend_execute_ex`, as Xdebug
  and Tideways do; built-ins through the same `zend_execute_internal` wrapper
  as on 8.1. Same metrics, settings and dashboards. A fatal error or `exit()`
  ends the open calls as `abort`, as on 8.x. Measured: about 106 ns per
  observed call at the defaults, and 4 to 6 ns for a call that isn't
  observed. Differences from PHP 8, in the README under "PHP 7.4":
  `php_errors_total` counts only errors that reach PHP's own error handler
  (not those a user error handler takes); return sizes count only results the
  caller uses; each call runs one C function deeper, so very deep recursion
  reaches the C stack limit sooner. PHP 8.0 stays unsupported.
- CI and the release build and test PHP 7.4 in the official images, including
  php-fpm; the build script falls back to archive.debian.org once the 7.4
  images' Debian mirrors are archived.

### Fixed

- The Grafana dashboard failed to import with "DashboardSpec.variables:
  Invalid value": the data source variable's `current` had no text and value,
  which the v2 schema requires. Fixed on main after the 0.0.6 tag; released
  here.

## 0.0.6

Less noise in what is observed by default, and filters in the dashboard.
On a framework application under 0.0.5, the most called functions were still
`preg_match`, `preg_replace` and `json_encode`, called thousands of times for
about a microsecond each, and every class's constructor had its own series.

### Changed

- **`functions = app` observes the built-ins where code waits, not where it
  computes**: `php_prometheus.app_categories` (new, default
  `db,cache,http,net,fs,proc,sleep`) lists the categories whose built-ins are
  observed. `regex`, `json`, `serialize`, `crypto` and `compress` stay
  categories, observed with `functions = all` or once added to
  `app_categories`. On the request-shaped benchmark the extension's added
  time is about a seventh of 0.0.4's, down from a third in 0.0.5.
- **Constructors defined in your code are not observed** with
  `functions = app`; their time counts in the function that created the
  object. `php_prometheus.app_constructors = 1` (new, default `0`) observes
  them. Built-in constructors are not affected: `PDO::__construct`, the
  database connect, is still observed. Not an `exclude` pattern, since
  `*::__construct` would match `PDO::__construct` too.
- **Every `php_function_*` series has a `category` label**:
  `php_function_calls_total{name="PDO::query",category="db",status="ok"}`.
  A function has one category, so this adds no series, and queries that sum
  by `name` are unchanged. `name="other"` is now one series per category.
  The label set changes, so each function starts new series after the
  upgrade, as it does at any restart.

### Added

- Grafana dashboard: **Category** and **Top N** (5, 10, 20, 50) variables;
  Category narrows Function and every function and category panel. Top-N
  panels say so in their titles ("Function Time, Top 10"). A panel with no
  data shows 0, except those whose message names the setting that turns them
  on, and series are coloured by name, so a function keeps its colour across
  panels and refreshes. With 0.0.5's metrics, which have no `category` label
  on function series, Category's "All" still works.

### Upgrading from 0.0.5

- To keep observing `preg_*`, `json_*` and the other computing built-ins,
  set `php_prometheus.app_categories = db,cache,http,net,fs,proc,sleep,regex,json,serialize,crypto,compress`.
- Queries that match a function series by its exact label set
  (`{name="f",status="ok"}` written out in a recording rule or an alert)
  still match: Prometheus matchers select on the labels they name. Scripts
  that compare the exposition text itself need the new label in the string.

## 0.0.5

Metrics about your own code. Up to 0.0.4 every function was observed: in a
framework application most of the series, and most of the overhead, were the
framework's own functions and small built-ins like `str_starts_with` or
`dirname`, called tens of thousands of times for a few hundred nanoseconds
each. Now the defaults observe the functions your team wrote and the
database, cache, HTTP and other I/O calls they make, and nothing else. On a
request-shaped benchmark the time the extension adds is about a third of
0.0.4's, with the memory and size collectors on.

### Changed

- **`php_prometheus.functions = app` by default** (new setting). A function is
  observed when it is defined in a file that doesn't match
  `php_prometheus.exclude_paths` (new setting, default `*/vendor/*`), when it
  is a built-in with a category (`db`, `cache`, `http`, `net`, `fs`, `regex`,
  `json`, `serialize`, `crypto`, `compress`, `sleep`, `proc`), or when
  `include` or a `categories` rule names it. Everything else is not observed
  at all, as with `exclude`: no series, and its time counts in the function
  that called it. The decision is made once per function per process; a
  call that isn't observed still pays the engine's own observer check, about
  7 ns (11 ns for built-ins on PHP 8.1). `functions = all` observes every
  function, as 0.0.4 did.
- **`php_prometheus.mode = self` by default** (was `leaf`). Your functions
  call the database, a cache or an HTTP API, so they are rarely leaves; in
  `self` mode a function's time is its own code plus the library code it
  calls, minus the observed calls it makes. That answers "which of my
  functions costs what".
- **`php_prometheus.collect_memory = 1` and `collect_sizes = 1` by default**
  (were `0`): about 10 ns each per observed call, worth it now that far fewer
  calls are observed. An active function has about 7 series instead of 3.
  `collect_cpu` stays off: two syscalls per timed call, about 350 ns or more.
- Memory peak is sampled at observed function boundaries, so with fewer
  calls observed it is a lower bound more often. Retained memory is exact.

### Added

- **Idle slots are recycled** (`php_prometheus.slot_idle_expiry`, new,
  default `3600` seconds, `0` turns it off). In a long-lived process group
  the table used to fill up with functions that ran once, and new functions
  went to `name="other"`. Now, while over 90% of `max_functions` are taken,
  the listener frees the slots of functions idle that long, until a tenth are
  free. Their counts move into hidden per-category slots, so category
  counters never go down; the function's own series disappear and start over
  at 0 if it runs again. `php_prometheus_recycled_slots_total` counts them.
  A call pays one extra load from a line that is written only on recycling;
  the benchmark shows no difference.
- **Up to 32 categories** (was 16): `php_prometheus.categories` can add 19.
  Shared memory at default settings is 552 KiB (was 528 KiB).
- A `proc` category: `exec`, `shell_exec`, `system`, `passthru`, `proc_open`,
  `proc_close`, `popen`, `pclose`.
- Swoole's coroutine clients in the built-in categories:
  `Swoole\Coroutine::sleep` and `Swoole\Coroutine\System::sleep` (`sleep`),
  its MySQL and PostgreSQL clients (`db`), Redis client (`cache`), HTTP and
  HTTP/2 clients (`http`), and its client and socket (`net`). Without them
  `functions = app` would hide a coroutine's waiting.
- `install.sh`: installs the release `.so` matching the machine's PHP
  version, NTS/ZTS, libc and CPU, checks it against `SHA256SUMS`, and enables
  it (with `phpenmod` on Debian and Ubuntu). README: a Quick start, a
  compatibility table, and recipes for Symfony and Laravel generated code.
- `bench/app.sh`: a request-shaped benchmark next to the call-heavy one.

### Upgrading from 0.0.4

- To keep 0.0.4's output, set `php_prometheus.functions = all`,
  `php_prometheus.mode = leaf`, `php_prometheus.collect_memory = 0` and
  `php_prometheus.collect_sizes = 0`.
- Series of library functions and uncategorized built-ins stop growing, and
  the functions that called them now include that time. `name="other"` and
  category totals no longer count them.
- On Symfony, add `*/var/cache/*` to `exclude_paths`; on Laravel,
  `*/storage/framework/*` and `*/bootstrap/cache/*`. Otherwise the generated
  container, proxies and compiled views count as your code.

## 0.0.4

### Fixed

- **The prebuilt glibc `.so` files of 0.0.3 failed to load on Ubuntu 22.04,
  Debian 12 and other systems older than glibc 2.38**, with `version
  'GLIBC_2.38' not found`. The release builds in the official PHP images, now
  based on a newer Debian, where `strtoul()` links to a symbol that exists
  only from glibc 2.38. Settings are parsed without it now, so the extension
  needs glibc 2.17 or newer again, whatever it was built on. PHP kept running
  without the extension in that case; nothing crashed.

### Added

- The build fails if the extension would need a glibc newer than 2.17, so a
  release can't ship a `.so` that older systems refuse.

## 0.0.3

### Fixed

- **`php_prometheus_workers` counted one process twice** when several of its
  threads ran their first PHP code at the same moment, as FrankenPHP worker
  mode does at startup. Each thread could see the process as new and
  register it. Now exactly one thread registers a process, and the listener
  counts each live process once even if it was listed twice.
- Releases were never published: the release workflow's version check read
  `<release>alpha</release>` from `package.xml`'s stability block along with
  the version. It now reads only the version. v0.0.1 and v0.0.2 can be
  published from their tags with Actions → Release → Run workflow.
- The Swoole CI job built Swoole without the OpenSSL headers it needs.

### Added

- `CONTRIBUTING.md`, `SECURITY.md`, `CODE_OF_CONDUCT.md`, issue templates and
  `.editorconfig`.

## 0.0.2

Scrapes now carry only what's happening: about 3 series per active function
instead of 21, in the way of nginx-prometheus-module. In a 200-function test
scrape: 632 series and 37 KiB, down from 4,803 series and 326 KiB.

### Changed

- **Histograms are off by default.** The duration histogram is now
  `php_function_duration_seconds_histogram` (was
  `php_function_duration_seconds`), turned on with
  `php_prometheus.duration_histogram = 1`; the category one is
  `php_category_duration_seconds_histogram` (was
  `php_category_duration_seconds`), with `php_prometheus.category_histogram =
  1`. A histogram writes 17 series per function where a gauge writes one; turn
  it on where you take percentiles. With both off, calls no longer touch the
  buckets.
- **The last call's duration is `php_function_duration_seconds`** (was
  `php_function_last_duration_seconds`), a gauge, and it is left out of a
  scrape once its function has had no call for `php_prometheus.gauge_expiry`
  seconds (default `15`; set it to your scrape interval; `0`: never). Activity
  is tracked by the listener between scrapes, so calls pay nothing for it.
  `php_prometheus.last_duration = 0` turns the gauge off.
- **Series whose value is 0 are not written**: a function's `exception` and
  `abort` series appear with the first one, a category with its first call,
  an error level with its first error, `name="other"` with its first call.
  Counters still never expire, since a counter that comes and goes loses
  increments in `rate()`. `php_prometheus.zero_series = 1` writes every label
  value from the start, as 0.0.1 did.
- `php_prometheus_sampled_calls_total` is counted per function now, instead
  of from the histogram buckets.

### Added

- `php_function_duration_seconds_total{name}` and
  `php_category_duration_seconds_total{category}`: total time of sampled
  calls, as the mode measures it. Top functions by time and averages
  (`rate(…_duration_seconds_total[5m]) / rate(php_function_calls_total[5m])`)
  without a histogram.

### Upgrading from 0.0.1

- Queries on `php_function_duration_seconds_sum` or `_count` become
  `php_function_duration_seconds_total` and `php_function_calls_total`; on
  `php_function_duration_seconds_bucket`, turn on `duration_histogram` and use
  `php_function_duration_seconds_histogram_bucket`.
- `php_function_last_duration_seconds` is now `php_function_duration_seconds`.
- Same for categories: `php_category_duration_seconds_sum` becomes
  `php_category_duration_seconds_total`.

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
