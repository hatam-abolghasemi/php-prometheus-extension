# PromQL starters

Queries for the questions people ask first.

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
`entrypoint_label_categories` with `db`, which is set explicitly with a
`type`):

```promql
topk(10, sum by (entrypoint) (rate(php_function_duration_seconds_total{category="db"}[5m])))
```

Function calls per request, and the endpoints doing the most work (a
jump after a deploy is a new loop or N+1):

```promql
topk(10, sum by (entrypoint) (rate(php_entrypoint_function_calls_total[5m]))
  / sum by (entrypoint) (rate(php_entrypoint_calls_total[5m])))
```

Which of your functions runs the most database time, and the most queries
(needs `caller_categories`, on with any `type`):

```promql
topk(10, sum by (caller) (rate(php_caller_duration_seconds_total{category="db"}[5m])))

topk(10, sum by (caller, name) (rate(php_caller_calls_total{category="db"}[5m])))
```

A handler stuck right now, and a consumer that stopped finishing work (needs
`entrypoint_liveness`, on with `type = worker`):

```promql
max by (entrypoint) (php_entrypoint_oldest_in_progress_seconds) > 600

time() - max by (entrypoint) (php_entrypoint_last_end_time_seconds) > 900
```

Workers growing towards `memory_limit` (needs `worker_lifecycle`):

```promql
max by (namespace, pod) (php_worker_memory_bytes_max)
  / max by (namespace, pod) (php_memory_limit_bytes) > 0.8
```

Cron runs of the last day that failed, and how long each run took (needs
`run_metrics`, on with `type = cron`); each run is a pod, so one series per
run:

```promql
max_over_time(php_run_exit_code[1d]) != 0

max_over_time(php_run_duration_seconds[1d])
```

Prepared statements executed per request, by entrypoint (a jump after a
deploy is usually an N+1; needs `entrypoint_label_categories` with `db`,
the default with `type` unset and set explicitly with a type):

```promql
sum by (entrypoint) (rate(php_function_calls_total{name="PDOStatement::execute"}[5m]))
  / sum by (entrypoint) (rate(php_entrypoint_calls_total[5m]))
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

Which handler or endpoint leaks: memory each call leaves allocated, worth
watching in workers and under Octane (needs `collect_memory`):

```promql
topk(10, sum by (entrypoint) (rate(php_entrypoint_memory_retained_bytes_total[5m]))
  / sum by (entrypoint) (rate(php_entrypoint_calls_total[5m])))
```

What makes calls fail, by exception class (needs `entrypoint_exceptions`, on
with any `type`):

```promql
topk(10, sum by (entrypoint, class) (rate(php_entrypoint_exceptions_total[5m])))
```

## Clients

The tables that take the most query time, and the functions of yours
running the most queries (needs `queries`, on with any `type`):

```promql
topk(10, sum by (operation, resource) (rate(php_client_operation_duration_seconds_total{type=~"pdo|mysqli|pgsql"}[5m])))

topk(10, sum by (caller, operation, resource) (rate(php_client_operations_total{type=~"pdo|mysqli|pgsql"}[5m])))
```

The statements taking the most time, with their text (needs
`query_fingerprint`):

```promql
topk(10, sum by (query_id) (rate(php_client_operation_duration_seconds_total{query_id!=""}[5m])))
  * on (query_id) group_left (statement) max by (query_id, statement) (php_client_query_info)
```

Failures by kind, any client, and deadlocks and lock waits per table:

```promql
sum by (type, error) (rate(php_client_errors_total[5m]))

sum by (resource, error) (rate(php_client_errors_total{error=~"deadlock|lock_timeout"}[5m]))
```

Transactions held open longest on average, by the function that commits
them:

```promql
topk(10, sum by (caller) (rate(php_client_operation_duration_seconds_total{operation="transaction"}[5m]))
  / sum by (caller) (rate(php_client_operations_total{operation="transaction"}[5m])))
```

A cache's hit ratio, by the function that reads it:

```promql
1 - sum by (caller) (rate(php_client_misses_total[5m]))
  / sum by (caller) (rate(php_client_operations_total{type=~"redis|predis",operation=~"get|hget|getex|getdel|hgetall",status="ok"}[5m]))
```

Messages published and consumed per queue or topic, and the average time a
message takes to handle:

```promql
sum by (type, resource, operation) (rate(php_client_messages_total[5m]))

sum by (resource) (rate(php_client_operation_duration_seconds_total{operation="handle"}[5m]))
  / sum by (resource) (rate(php_client_operations_total{operation="handle"}[5m]))
```

A poison message (redelivered again and again), and a Kafka producer whose
flush timed out (messages lost if the process exits):

```promql
sum by (resource) (rate(php_client_redeliveries_total[5m])) > 0

sum by (pod) (increase(php_client_errors_total{type="rdkafka",operation="flush"}[15m])) > 0
```

## Crashes

PHP processes that died on a signal (a crash in PHP or an extension; nginx
answers 502). The [log line](configuration.md#settings) names the call:

```promql
sum by (namespace) (increase(php_process_crashes_total[5m])) > 0
```

## Short-lived processes

A cron run, or any process that ends within a scrape or two, is first scraped
with its final values, so `rate()` and `increase()` count it as 0. Count a
series that did not exist when the window started from 0 instead
([workloads](workloads.md#counting-a-run-from-0)):

```promql
# calls per function over the last hour, runs that started within it included
sum by (name) (
  (max_over_time(php_function_calls_total[1h]) unless php_function_calls_total offset 1h)
    or increase(php_function_calls_total[1h])
)
```

For a rate, divide by the window in seconds:

```promql
sum by (name) (
  (max_over_time(php_function_duration_seconds_total[5m]) unless php_function_duration_seconds_total offset 5m)
    or increase(php_function_duration_seconds_total[5m])
) / 300
```

The same form works for every counter here, histogram buckets included. It
reads each series three times instead of once.

