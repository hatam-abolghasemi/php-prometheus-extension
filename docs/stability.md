# Stability

What 1.x keeps compatible.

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
