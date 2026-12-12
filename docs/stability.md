# Stability

What 2.x keeps compatible.

Since 1.0.0 the extension follows [semantic versioning](https://semver.org).
Within a major version, a minor or patch release never breaks a query, a
dashboard or an ini file that worked with an earlier release of it:

- **Kept:** metric names and types, label names and what their values mean
  (`status`, `category`, `type`, `connection`, `phase`, `operation`,
  `resource`, `error`, …), setting names, their valid values and their
  defaults, and what each metric counts as its `# HELP` line says.
- **May be added in a minor release:** metrics, labels on new metrics,
  settings (off, or with a default that changes nothing), categories,
  connection types, clients and their operations, error kinds, and series
  that only appear with a new setting on.
- **Not covered:** `# HELP` wording, the startup line, the order of series in
  a scrape, the shared memory layout (internal: the listener and the workers
  always run the same build), performance numbers, and the Grafana
  dashboard's layout, which follows the metrics but may change in any
  release.

A change outside this needs the next major version, and the CHANGELOG lists
it under "Breaking". 2.0.0 broke 1.x in one place: the database query
metrics became client operations ([CHANGELOG](../CHANGELOG.md#200)).
