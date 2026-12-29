# Grafana dashboard

The dashboard in `grafana/`: tabs, filters and what each needs.

[`grafana/php-dashboard.json`](../grafana/php-dashboard.json) is a Grafana 13
dashboard (schema v2) with eight tabs: Overview, Business, Functions,
Entrypoints, Connections, Categories, Resources and Runtime. Import it under Dashboards → New → Import.

The bar at the top filters every tab: cluster (`k8s_source_cluster`), one
namespace, component and pod, the labels a Kubernetes scrape usually adds.
Component is the Deployment, StatefulSet, DaemonSet or CronJob, read from the
pod name, so it needs no kube-state-metrics, and it narrows every panel, also
while Pod is All (a hidden `pod_suffix` constant holds the pod-name suffixes it
strips). Each tab adds its own filters:
category and function on Functions and Resources, category on Categories,
entrypoint on Entrypoints, client type and target on Connections, event
tables, two funnel steps and entrypoint on Business. Top panels
show 10, chosen over the whole selected range. Where your scrapes carry no cluster label, the Cluster filter stays
empty and every panel still works. Panels for settings that are off
(`duration_histogram`, `category_histogram`, `entrypoint_histogram`,
`connection_histogram`, `connection_lifetime`, `entrypoint_callers`, `entrypoint_connections`,
`entrypoint_errors`, `entrypoint_exceptions`,
`entrypoint_label_categories`,
`collect_cpu`, and `collect_memory` or `collect_sizes` if you turn them off)
say which setting they need. With `function_metrics = top` (the `api`
default) the Functions and Resources tabs show the top functions of each pod
and `other`, your own functions only with a `type` (`function_categories`);
with `function_metrics = 0` (the default with `type` unset) only the
database, cache and HTTP functions labelled by entrypoint. The panels on
those labelled series need `entrypoint_label_categories`, which every `type`
sets empty. Categories and
the category panels of Overview are complete either way.
Per-call averages assume `sample_rate = 1`.

The Business tab reads the same metrics as business numbers. Choose the
tables where an insert is an event worth counting, such as orders or payments,
in Event tables:

- Events in the range, per minute, and against the same time a week before
  (needs `queries`, on with any `type`, and a week of history). They count
  statements that succeeded: one rolled back later counts, and one inserting
  several rows counts once. Read the trend; the database has the exact number.
  The comparison counts every pod of the chosen components, whatever Pod says,
  since last week's pods are gone.
- Funnel: successful calls of a second entrypoint per call of a first, such as
  check out per open basket. Requests, not people.
- Time Waited, CPU Time per Event and the What to Fix First table: which
  entrypoints keep callers waiting most in total, what share of their calls
  fails, and their share of the CPU. Choose an API component to leave workers
  and crons out. An entrypoint called inside another counts in both.

To count a business action exactly, with the exceptions that stop it, name its
function in `entrypoints` ([named entrypoints](entrypoints.md#named-entrypoints)).

The Entrypoints tab also shows exceptions by class, and peak and retained
memory per request: in a worker or under Octane, the entrypoint whose retained
memory stays above 0 is the one that leaks. Its table has a calls / req
column, and Function Calls per Request, Top 10 shows the jump when a deploy
adds a loop or an N+1. HTTP Requests per Request by Target and New HTTP
Connections per Request by Target do the same for curl, and show a handle
that is not reused (`entrypoint_connections`). The Functions tab shows database, cache and HTTP time
and calls by the function of yours that made them (Database, Cache and HTTP
Time by Caller; Calls by Caller), which need `caller_categories`, on with any
`type`. Pod Status shows each pod's `type`.

Collapsed rows for the long-running and one-shot processes: Liveness on the
Entrypoints tab (calls in progress, the oldest call still running, time since
the last end: `entrypoint_liveness`), and Workers (oldest worker age, the
calls it has handled, memory against `memory_limit`: `worker_lifecycle`) and
Cron Runs (a Runs table with one row per component: its last start and end,
how many runs, how many failed and the longest; duration and failed runs over
time: `run_metrics`) on the Runtime tab. A collapsed
Clients row on the Connections tab has an Operations table (one row per
component, type, target, operation, resource and caller: operations, time,
average, errors, messages and misses, and the statement with
`query_fingerprint`; type and operation are coloured pills, and an empty cell
is `–`), operation time by resource, operations by caller,
errors by kind, messages and their bytes by queue or topic, redeliveries,
handling time per message, cache hit ratio, the last duration of the slowest
operations (`last_duration`), and the statements taking the most time
(`query_fingerprint`). The collapsed "The extension itself" row on the
Runtime tab shows how full its tables are (function, entrypoint and target
slots), what a full table left out or counted under `other`, recycled slots,
the shared memory size, scrape write time and untimed calls.

The tables (Functions, Entrypoints, Connection Targets, Categories) have one
row per component: a share or calls per request is within its component. The
component's colour is its workload kind, read from the pod name like the
component: blue Deployment, purple CronJob, green StatefulSet, yellow
DaemonSet or Job, grey anything else. A plain Job's pod is named like a
DaemonSet's, so it shows yellow. Per-pod panels, Pod Status included, are in
the collapsed "Per pod" rows of Overview and Runtime: on a production
namespace with many pods they are useful one pod at a time, not at a glance.

A panel with a line per pod, function, entrypoint, target, queue or caller
draws the top 10 of the selected range, and so does Pod Status with its rows:
with hundreds of pods the browser gets 10 lines, not hundreds. Choose a
component or a pod at the top to see the others. Prometheus still reads every
selected pod's series to rank them, so on a very large namespace choose a
component, and a longer refresh than the default 30 s.

Every counter panel counts a series that first appears inside its window from
0 ([workloads](workloads.md#counting-a-run-from-0)), so a cron run that lingers
for a scrape shows on every tab like any other component, and a function first
called in a long-running process counts from its first call. A short-lived
series draws as a block about one rate interval wide; table and stat totals
are exact. A rate, a count or a per-request value draws 0 in a step where its
series has nothing (no calls, no messages, no requests), so lines do not break
into dots; a gauge of an age, a time or a size stops instead, since 0 would
read as a value.

