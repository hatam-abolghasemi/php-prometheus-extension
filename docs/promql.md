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
