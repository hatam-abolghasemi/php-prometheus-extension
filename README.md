<div align="center">

# php-prometheus-extension

**Your PHP code's functions, and the database, cache, queue and HTTP calls they make, as Prometheus metrics. One `.so`, no code change.**

[![CI](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml/badge.svg)](https://github.com/hatam-abolghasemi/php-prometheus-extension/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/hatam-abolghasemi/php-prometheus-extension)](https://github.com/hatam-abolghasemi/php-prometheus-extension/releases/latest)
![PHP](https://img.shields.io/badge/php-7.0%20to%207.4%20%7C%208.1%20to%208.6-777BB4?logo=php&logoColor=white)
![NTS and ZTS](https://img.shields.io/badge/NTS%20%26%20ZTS-supported-success)
![License](https://img.shields.io/badge/license-Apache%202.0-blue)

</div>

A PHP extension that exposes metrics about the functions your team wrote, and
the SQL, Redis, RabbitMQ, Kafka, curl and other calls they make, in
Prometheus format, at
`GET /metrics`. Metrics, not traces: every call adds into counters, nothing is
kept per request. Load one `.so`; change nothing else. It works the same under
php-fpm, Apache, CLI workers, Swoole, RoadRunner and FrankenPHP, whatever the
framework.

```
php_function_calls_total{name="App\\Service\\OrderService::place",status="ok"} 18234
php_function_duration_seconds_total{name="App\\Service\\OrderService::place"} 412.83
php_function_duration_seconds{name="PDOStatement::execute"} 0.0031
php_category_duration_seconds_total{category="db"} 1204.5
```

What you get:

- **Your functions**: calls by outcome, time, memory and argument sizes, for
  the code outside `vendor/`, with `function_metrics = 1` (for workers and
  crons), or for the 10 slowest and the 10 most memory-keeping functions per
  pod with `function_metrics = top` (for APIs). With a `type` the series are
  your own code only: PHP's database, cache, HTTP and file calls are counted
  in the category totals, callers and clients instead (`function_categories`
  brings their series back). Framework internals and small built-ins stay
  out.
- **What you ask of your databases, caches and brokers**: every SQL query and
  transaction, Redis command, RabbitMQ and Kafka operation by its table,
  database, queue or topic and the function of yours that ran it, with its
  time, deadlocks, timeouts and other failures by kind, cache misses,
  messages and the time each one takes to handle. PDO, mysqli, pgsql,
  phpredis, Predis, the amqp extension, php-amqplib and rdkafka, detected on
  their own ([clients](docs/clients.md)).
- **Who calls what**: database, cache and HTTP calls by the function of yours
  that made them, and function calls per request, which jump when a deploy
  adds a loop or an N+1.
- **Your endpoints, handlers and commands**: time, CPU, memory (and which one
  leaks), errors, exceptions by class, connects and database time per
  controller, route, message handler or console command
  ([entrypoints](docs/entrypoints.md)).
- **Your dependencies**: which databases, caches, brokers and HTTP hosts the
  app connects to, how often, how long it takes, and how many connections are
  open ([connections](docs/connections.md)).
- **The runtime**: errors by level, garbage collection, autoloading.
- **Your crons, without a Pushgateway**: a command that runs for a second is
  kept up until it has been scraped once (`linger`), with its start, duration and exit code,
  and PromQL counts each run from 0 ([workloads](docs/workloads.md)).
- **Your workers**: handlers stuck right now, consumers that stopped
  finishing work, and processes growing towards `memory_limit`.
- **Cheap and out of the way**: about 100 ns per observed call, no
  allocation or lock on the hot path, syscalls only for functions slow
  enough to need CPU time, and a separate process serves
  the scrape ([cost](docs/cost.md)).
- **Stable**: since 1.0.0 metric names, labels, settings and defaults follow
  semantic versioning ([stability](docs/stability.md)).

## Quick start

On a server or VM, install the build that matches your PHP, turn it on for
php-fpm and restart it:

```bash
curl -fsSL https://raw.githubusercontent.com/hatam-abolghasemi/php-prometheus-extension/main/install.sh | sudo sh
echo 'php_prometheus.enable = 1' | sudo tee /etc/php/8.3/fpm/conf.d/99-php_prometheus-enable.ini
sudo systemctl restart php8.3-fpm
curl -s 127.0.0.1:9970/metrics | grep -E '^php_(entrypoint|category)_calls_total' | head
```

In a container built on an official `php` image:

```dockerfile
RUN curl -fsSL https://raw.githubusercontent.com/hatam-abolghasemi/php-prometheus-extension/main/install.sh | sh \
 && printf 'php_prometheus.enable = 1\n' > "$PHP_INI_DIR/conf.d/zz-php_prometheus.ini"
EXPOSE 9970
```

`php_prometheus.enable = 1` is the only setting needed. Point Prometheus at
port `9970` and import the [Grafana dashboard](grafana/php-dashboard.json).

The defaults suit a Symfony API as they are: entrypoints, errors and
connections per endpoint, time by category, open connections and CPU time
are on; a series per function is off. With `php_prometheus.type = api` the
series are those of your own functions, the top ones. For queue consumers and crons, add
`php_prometheus.type = worker` or `cron`: each type turns on what suits it
([workloads](docs/workloads.md)). Any of them
can be overridden ([configuration](docs/configuration.md)). Laravel's
settings are in [configuration](docs/configuration.md#what-is-tracked) and
[entrypoints](docs/entrypoints.md). The listener binds to every interface; on
a machine reachable from outside, set `php_prometheus.listen =
127.0.0.1:9970` or use `auth_token_file`.

## Documentation

| | |
|---|---|
| [Install](docs/install.md) | builds, `install.sh`, from source, and what it runs on |
| [Configuration](docs/configuration.md) | every setting, what is observed, modes, per-worker counting |
| [Entrypoints](docs/entrypoints.md) | per-endpoint metrics, presets for Symfony and Laravel, errors per endpoint |
| [Clients](docs/clients.md) | SQL queries and transactions, Redis commands, RabbitMQ and Kafka operations |
| [Connections](docs/connections.md) | connects, curl transfers and open connections by target |
| [Metrics](docs/metrics.md) | every metric and label, and how many series to expect |
| [PromQL starters](docs/promql.md) | queries for the first questions |
| [Grafana dashboard](docs/grafana.md) | the dashboard's tabs and filters |
| [Workloads](docs/workloads.md) | the `api`, `worker` and `cron` types; crons without a Pushgateway |
| [Runtimes](docs/runtimes.md) | PHP 7, PHP 8.1.0 to 8.1.2, Swoole, RoadRunner, short CLI commands |
| [Troubleshooting](docs/troubleshooting.md) | what to send when PHP crashes, and limits worth knowing |
| [Cost](docs/cost.md) | what it costs, and how it differs from a profiler |
| [Design](docs/design.md) | how it works, and why |
| [Stability](docs/stability.md) | what 2.x keeps compatible |

## Compatibility

PHP 7.0 to 7.4 and 8.1 to 8.6 (not 8.0), NTS and ZTS, Linux on x86_64 and
aarch64 with glibc 2.17+ or musl. php-fpm, Apache `mod_php`, CLI,
FrankenPHP, Swoole and RoadRunner; any framework. Details in
[install](docs/install.md#compatibility).

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).
To change the code, start with the [maintainer docs](docs/maintainers/README.md).
Report vulnerabilities privately, as described in [SECURITY.md](SECURITY.md).
Changes are listed in [CHANGELOG.md](CHANGELOG.md).

## License

[Apache 2.0](LICENSE)
