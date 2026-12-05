# Grafana dashboard

The dashboard in `grafana/`: tabs, filters and what each needs.

[`grafana/php-dashboard.json`](../grafana/php-dashboard.json) is a Grafana 13
dashboard (schema v2) with seven tabs: Overview, Functions, Entrypoints,
Connections, Categories, Resources and Runtime. Import it under Dashboards → New → Import.

The bar at the top filters every tab: cluster (`k8s_source_cluster`), one
namespace, component and pod, the labels a Kubernetes scrape usually adds.
Component is the Deployment, StatefulSet, DaemonSet or CronJob, read from the
pod name, so it needs no kube-state-metrics, and it narrows every panel even
while Pod is All; a hidden `pod_suffix` constant holds the pod-name suffixes it
strips. Each tab adds its own filters:
category and function on Functions and Resources, category on Categories,
entrypoint on Entrypoints, client type and target on Connections. Top panels
show 10. Where your scrapes carry no cluster label, the Cluster filter stays
empty and every panel still works. Panels for settings that are off
(`duration_histogram`, `category_histogram`, `entrypoint_histogram`,
`connection_histogram`, `connection_lifetime`, `entrypoint_callers`, `entrypoint_connections`,
`entrypoint_errors`,
`entrypoint_label_categories`,
`collect_cpu`, and `collect_memory` or `collect_sizes` if you turn them off)
say which setting they need.
Per-call averages assume `sample_rate = 1`.

Split by, at the end of the bar, decides how the tables (Functions,
Entrypoints, Connection Targets, Categories) group their rows: one per
component (the default), one per pod, or `total`, one for everything
selected. With component or pod, a function's share and its calls per request
are within its own component or pod, so an API and a consumer built from the
same code show side by side instead of added together. Click a component or
pod cell to filter the dashboard to it. Pod Status is always one row per pod
and shows its component too.
