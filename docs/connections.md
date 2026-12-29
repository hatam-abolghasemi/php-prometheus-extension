# Connections

Which databases, caches, brokers and HTTP hosts the app connects to.

Which external targets the app connects to, how often, and how long the
connect takes. On by default (`connections = 0` turns it off). The target is
read from the connect call's own arguments, so it is the name the app asked
for (a DSN host, a Redis host, a URL host) before any DNS resolution:
`host:port`, `unix:<path>`, or `localhost` for a MySQL or PostgreSQL client's
default socket. Never user, password, database, path or query.

| `type` | Connect calls |
|---|---|
| `pdo` | `PDO::__construct`, `PDO::connect` (MySQL, PostgreSQL, SQL Server, dblib; other drivers as `<driver>:`; SQLite is a file, not counted) |
| `mysqli` | `mysqli::__construct`, `mysqli::connect`, `mysqli::real_connect`, `mysqli_connect`, `mysqli_real_connect` |
| `pgsql` | `pg_connect`, `pg_pconnect` |
| `redis` | `Redis::connect`, `open`, `pconnect`, `popen`; `RedisCluster::__construct` (its first seed) |
| `amqp` | `AMQPConnection::connect`, `reconnect`, `pconnect`, `preconnect` |
| `socket` | `stream_socket_client`, `fsockopen`, `pfsockopen`, `socket_connect`: Predis, php-amqplib and other pure-PHP clients |
| `swoole` | `Swoole\Coroutine\Client::connect`, `Swoole\Coroutine\Redis::connect`, `Swoole\Coroutine\MySQL::connect` |
| `http` | each curl transfer: `curl_exec`, and each handle `curl_multi_info_read` returns |

- **Connects**: `php_connections_opened_total` by `type`, `target`,
  `persistent` and `status` (`error`: the call returned false or threw, or a
  timeout ended it), and the connect time. Under php-fpm without persistent
  connections every request reconnects, so this is the connect rate the
  database sees; with persistent connections, Octane or Swoole it should stay
  near 0, and a spike is a reconnect storm. A persistent connect call
  (`pconnect`, `PDO::ATTR_PERSISTENT`) that reuses the process's connection
  counts too, with a connect time near 0.
- **HTTP**: after each transfer, libcurl's own numbers. `php_http_client_requests_total`
  by `connection`: `new` or `reused` (all `new` means keep-alive isn't
  working), and `php_http_client_phase_seconds_total` by `phase`: `dns`, `connect`
  and `tls` on new connections, `ttfb` (request sent to first response byte)
  on all. The target is `scheme://host:port` of the effective URL. A transfer
  that fails to resolve, connect or finish its TLS handshake counts as
  `php_connections_opened_total{type="http",status="error"}`.
- Connect calls are hooked whether or not they are observed as functions:
  `functions = app` or `exclude` don't hide them.
- `max_targets` bounds the series: curl to user-controlled hosts (webhooks)
  can't grow them without limit. Over it, or outside `connection_targets`,
  counts go to `target="other"`; `php_prometheus_targets_overflow_total`
  counts the first case. Once the table is over 90% full, a target idle for
  `slot_idle_expiry` seconds gives its slot, and its series, to a new one: a
  burst of one-off hosts doesn't keep later targets in `other`. A target with
  an open connection (`connection_lifetime`) keeps its slot.
- Not seen: `file_get_contents('http://…')` and other stream wrappers, gRPC
  (its C core keeps its own connections), and libraries that connect inside
  their own C code without a PHP call: librdkafka (Kafka) connects to its
  brokers from its own threads, so a Kafka client has
  [operations](clients.md#kafka) but no connects.
- What the app does on those connections (queries, commands, publishes,
  consumes) is in [clients](clients.md).

## Open connections

On by default (`php_prometheus.connection_lifetime = 0` turns it off),
it adds how many connections are open now and how old the oldest one is, by
type, target and persistent:

```
php_connections_open{type="redis",target="10.0.0.5:6379",persistent="false"} 12
php_connection_age_seconds_max{type="redis",target="10.0.0.5:6379",persistent="false"} 3604.2
```

Worth it where connections outlive a request: Swoole, RoadRunner, Octane,
FrankenPHP's worker mode, CLI workers. A count that keeps growing is a leak;
an age far past your server's idle timeout is a connection that will fail on
its next use. Under php-fpm a request's connections close with it, so the
count is about the busy workers times the targets they use.

- A connection is open from a successful connect until the object that holds
  it (PDO, mysqli, Redis, AMQPConnection, a Swoole client) is freed or closed
  (`mysqli::close()`, `Redis::close()`, `pg_close()`, `socket_close()`, ...),
  or until its stream or `pg_connect()` resource is closed. curl is
  different: see below.
- Nothing hooks the destruction of other extensions' objects, which would not
  be safe. Each worker checks the objects it holds against PHP's object store
  at each request end and once a second in workers whose request never ends,
  so a closed connection leaves the count up to a second late. A worker that
  dies (or is killed) has its entries freed at the next scrape.
- A persistent connection (`pconnect`, `PDO::ATTR_PERSISTENT`) counts while a
  request holds it: the socket stays open after the request, the PHP object
  does not.
- At most 4096 open connections per process group and 256 per thread are
  tracked; beyond them, `php_prometheus_connections_untracked_total` counts
  the rest. The table takes 64 KiB of shared memory, only with the setting on.

### curl

libcurl keeps connections in the handle's own cache, not in a PHP object, and
never says when it closes one. So for `type="http"` the count is the
connections a live curl handle can still reuse:

- The holder is the easy handle for `curl_exec()`, or the multi handle for
  `curl_multi_*`. A connection counts while its holder lives.
- It stops counting once it has been idle for 118 s (libcurl's default
  `CURLOPT_MAXAGE_CONN`). Options set on the handle are not read: a handle
  with other limits is counted with the defaults.
- On PHP 8.5 and newer with libcurl 8.2 or newer, each transfer says which
  connection it used (`CURLINFO_CONN_ID`), so each connection is counted once
  and its age is its own. Before that, a new connection adds one, a reuse
  refreshes the holder's connections to that target, and at most 5 per
  holder and target are counted (libcurl's default cache size).
- An easy handle that opens a new connection to a target it already used
  drops the ones it held there: libcurl would have reused one that still
  worked, so they were closed by the server or expired.
- A connection the server closed after the last transfer counts until the
  handle's next transfer to that target, or 118 s.

## By entrypoint

```ini
php_prometheus.entrypoint_connections = 1
```

(with `entrypoint_callers` set) counts connects and curl transfers by the
entrypoint whose call made them, `""` outside any (bootstrap, a kernel
listener, a CLI command, a worker's startup):

```
php_entrypoint_connections_opened_total{entrypoint="App\\Controller\\CheckoutController::pay",type="pdo",target="db:3306",persistent="false",status="ok"} 1830
php_entrypoint_connection_connect_seconds_total{entrypoint="App\\Controller\\CheckoutController::pay",type="pdo",target="db:3306",persistent="false"} 5.49
php_entrypoint_http_client_requests_total{entrypoint="App\\Controller\\CheckoutController::pay",target="https://psp.example:443",connection="new"} 1830
```

Divided by `php_entrypoint_calls_total`, that is connects per request: 1 to
the same database on every request means no reuse. The pairs share the
`max_targets` table with the targets; when it is full, the per-target series
still count and `php_prometheus_targets_overflow_total` says so. One more
lookup per connect, nothing on ordinary calls.

Cost: nothing on ordinary calls. About 1 µs per connect, against 12 µs for a
local TCP connect, and one `curl_getinfo()` per transfer (`bench/`,
[cost](cost.md)).
