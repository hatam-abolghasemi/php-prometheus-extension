# Documentation

- [Install](install.md): builds, `install.sh`, from source, and what it runs on
- [Configuration](configuration.md): every setting, what is observed, modes, per-worker counting
- [Entrypoints](entrypoints.md): per-endpoint metrics, framework presets, errors per endpoint
- [Clients](clients.md): SQL queries and transactions, Redis commands, RabbitMQ and Kafka operations
- [Connections](connections.md): connects, curl transfers and open connections by target
- [Metrics](metrics.md): every metric and label, and how many series to expect
- [PromQL starters](promql.md): queries for the first questions
- [Grafana dashboard](grafana.md): the dashboard's tabs and filters
- [Workloads](workloads.md): the `api`, `worker` and `cron` types; crons without a Pushgateway
- [Runtimes](runtimes.md): PHP 7, PHP 8.1.0 to 8.1.2, Swoole, RoadRunner, short CLI commands
- [Troubleshooting](troubleshooting.md): what to send when PHP crashes, and limits worth knowing
- [Cost](cost.md): what it costs, and how it differs from a profiler
- [Design](design.md): how it works, and why
- [Stability](stability.md): what 2.x keeps compatible
- [Decisions](decisions/): records of the larger choices
- [Maintainers](maintainers/README.md): for people changing the code: architecture, rules, checklists, PHP version traps, debugging, the resource ledger
