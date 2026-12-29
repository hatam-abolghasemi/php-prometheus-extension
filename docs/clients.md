# Clients

What the app asks of its databases, caches and brokers: each SQL query and
transaction, Redis command, RabbitMQ and Kafka operation, by its shape, never
its values.

```
php_client_operations_total{type="pdo",target="db-main:3306",operation="select",resource="orders",caller="App\\Repository\\OrderRepository::findOpen",status="ok"} 1840
php_client_operations_total{type="redis",target="cache:6379",operation="get",resource="0",caller="App\\Cache\\Prices::get",status="ok"} 92311
php_client_misses_total{type="redis",target="cache:6379",operation="get",resource="0",caller="App\\Cache\\Prices::get"} 4120
php_client_operations_total{type="amqp",target="rabbit:5672",operation="handle",resource="orders",caller="App\\Consumer\\OrderConsumer::run",status="ok"} 512
php_client_operation_duration_seconds{type="rdkafka",target="kafka-1:9092",operation="produce",resource="payments",caller="App\\Payments\\Publisher::send"} 0.000004
php_client_errors_total{type="pdo",target="db-main:3306",operation="update",resource="stock",caller="App\\Stock\\Reserve::run",error="deadlock"} 3
```

## Turning it on

`queries = 1`, on with any [type](configuration.md#types). Every client below
is then covered as soon as the app uses it: an extension's functions and a
library's classes are recognized by name the first time they run, so a
client the app doesn't use costs nothing. To leave some out:

```ini
php_prometheus.clients_disabled = predis,amqplib   ; everything else stays on
; or name the only ones to cover:
php_prometheus.clients = pdo,redis                 ; default: auto (every client)
```

The names are the values of the `type` label: `pdo`, `mysqli`, `pgsql`,
`redis`, `predis`, `amqp`, `amqplib`, `rdkafka`. A client left out is not
hooked at all.

## Metrics

| Metric | Type | |
|---|---|---|
| `php_client_operations_total` | counter | operations by `status`: `ok`, `error` (it threw, or reported a failure through its result), `abort` (a fatal error or timeout ended it) |
| `php_client_operation_duration_seconds_total` | counter | their total wall time |
| `php_client_operation_duration_seconds` | gauge, last value | the last one's time; gone after `gauge_expiry` seconds without one, like the function and HTTP gauges |
| `php_client_messages_total` | counter | RabbitMQ and Kafka: messages published or produced, and received |
| `php_client_message_bytes_total` | counter | the bytes of their bodies |
| `php_client_misses_total` | counter | Redis read commands that found nothing |
| `php_client_redeliveries_total` | counter | RabbitMQ messages received again |
| `php_client_errors_total` | counter | failed operations by `error`, the [kind of failure](#errors) |
| `php_client_query_info` | gauge, always 1 | with [`query_fingerprint`](#query-fingerprint): each statement's text |

Every family has the same labels: `type`, `target`, `operation`, `resource`
and `caller` (and `error` on the errors, `query_id` with `query_fingerprint`).

- `type`: the client.
- `target`: `host:port` (or `unix:<path>`) the connection was opened to,
  never a user, password or database name. For `pdo`, `mysqli`, `pgsql`,
  `redis` and `amqp` it comes from the [connect](connections.md), so it needs
  `connection_lifetime` (on by default) and is `""` for SQLite. Predis and
  php-amqplib give it from the client's own parameters, Kafka from the
  first broker of the client's `metadata.broker.list` or `bootstrap.servers`.
- `operation`: what was asked, by client, below.
- `resource`: what it was asked of: the first table, the Redis database, the
  queue, exchange or topic. Never a key, a value or a message.
- `caller`: the nearest observed function below the operation, as for
  [callers](configuration.md#callers). With `functions = app` that is your
  repository, cache or consumer, past Doctrine, Eloquent, Predis, php-amqplib
  or a framework's transport, which are not observed.

## SQL

| `type` | Operations |
|---|---|
| `pdo` | `PDO::query`, `PDO::exec`, `PDO::prepare` then each `PDOStatement::execute`, `beginTransaction`, `commit`, `rollBack` |
| `mysqli` | `query`, `real_query`, `multi_query`, `execute_query`, `prepare` then each `mysqli_stmt::execute`, `begin_transaction`, `commit`, `rollback`; as methods or functions |
| `pgsql` | `pg_query`, `pg_query_params`, `pg_prepare` then each `pg_execute` |

- `operation`: the statement's first keyword, `select`, `insert` (and
  `replace`), `update`, `delete`, or `other` (DDL, `WITH`, `SET`, ...);
  `begin`, `commit` and `rollback` for the transaction calls.
- `resource`: the first table after `FROM` (at the top level, not in a
  subquery), `INTO` or `UPDATE`, lowercased, quotes dropped, a schema kept
  (`main.orders`); `""` when there is none.
- A small scanner, not a SQL parser: it reads up to 4 KiB of the statement,
  skips comments, strings and parentheses, and stops at the first table. A
  prepared statement is read once, at its prepare, and counted at each
  execute; one prepared before the extension could read it counts with
  `operation="other"`.

### Transactions

A transaction is an operation of its own, `operation="transaction"`, from
its begin to its commit (`resource="commit"`) or rollback
(`resource="rollback"`): how long it held its locks.

```
php_client_operation_duration_seconds_total{type="pdo",target="db-main:3306",operation="transaction",resource="commit",caller="App\\Order\\Place::run"} 41.3
```

Its caller is the function that committed or rolled back. Seen through the
clients' calls above; a transaction begun with `START TRANSACTION` in SQL is
counted as statements only.

### Errors by SQLSTATE

A failed statement, thrown or returned as `false` by a client in silent mode,
is counted in `php_client_errors_total` by the kind its SQLSTATE names:

| `error` | SQLSTATE, driver code |
|---|---|
| `deadlock` | class `40` (deadlock, serialization failure), MySQL 1213 |
| `lock_timeout` | MySQL 1205 and 3572, PostgreSQL `55P03` |
| `timeout` | PostgreSQL `57014` (`statement_timeout`), MySQL 3024 (`max_execution_time`) |
| `connection` | class `08`, `57P`, MySQL 2002, 2003, 2006, 2013, 2055 |
| `constraint` | class `23`: duplicate key, foreign key, not null |
| `syntax_or_access` | class `42`: syntax, a missing table or column, a permission |
| `data` | class `22`: a value out of range, invalid input |
| `resources` | class `53`: too many connections, out of memory or disk |

pgsql gives no SQLSTATE for a failed `pg_query`, so its kind comes from the
message, in English. On PHP 7, pgsql's connection is a resource: its
operations have their target, and its failures are `other`.

### Query fingerprint

`query_fingerprint = 1` (off by default, in every type) tells statements
apart, not only tables: a `query_id` label on the SQL series, and the
statement itself, once, in `php_client_query_info`:

```
php_client_operations_total{type="pdo",target="db-main:3306",operation="select",resource="users",query_id="27ffff8de39f",caller="App\\Repository\\UserRepository::find",status="ok"} 1840
php_client_query_info{query_id="27ffff8de39f",statement="SELECT id, name FROM users WHERE id = ? AND name <> ? LIMIT ?"} 1
```

- Normalized: string literals, numbers and placeholders (`?`, `:name`,
  `$1`) become `?`; a list of only `?` becomes `(?)`, so `IN (1, 2, 3)` and
  `IN (4)` are one statement; rows of `VALUES` collapse to one; comments go
  and whitespace is one space. A double-quoted text is taken for a value
  (MySQL's strings), never kept, so no value reaches `/metrics`; PostgreSQL
  and SQLite identifiers quoted that way show as `?`. So do PostgreSQL's
  dollar-quoted strings and array elements. A backslash before a quote ends a
  string on some databases and not on others: the reading that closes every
  string is taken, and when both do, the text stops at that string.
- `query_id` is 12 hex digits of a hash of the normalized statement: the
  same statement has the same id in every pod and every release. Operations
  that aren't SQL have `query_id=""`.
- Statements are stored in shared memory, `max_queries` of them (1 KiB
  each, cut at 1008 bytes), made only when on. Once it is full, new
  statements count with `query_id="other"` and have no info series.
- Cost: a prepared statement is normalized once, at its prepare. A thread
  remembers each SQL string's `query_id` by the hash PHP already keeps in the
  string, so SQL that is run again (an ORM's query cache, a literal in the
  code) costs one lookup: nothing measurable. SQL with values written into
  it is new text at every call and is normalized each time: about 0.3 µs for
  a 70-byte statement (measured, PHP 8.3).
- ⚠️ `php_client_query_info` puts your schema (tables, columns, statement
  shapes) on `/metrics`, and `listen` binds to `0.0.0.0` by default: protect
  it with `auth_token_file`, or listen on an address only Prometheus
  reaches. That is why it is off by default.

## Redis

| `type` | Operations |
|---|---|
| `redis` | every command of phpredis's `Redis` and `RedisCluster` |
| `predis` | every command through `Predis\Client` (`$client->get(...)`), and its pipelines (`operation="pipeline"`) and transactions (`exec`) |

- `operation`: the command, lowercased: `get`, `hgetall`, `setex`, ... at
  most a few hundred values.
- `resource`: the database number: 0 after a connect, the number after
  `select`, Predis's `database` parameter until a `select`; `0` for a
  cluster.
- **Misses**: `get`, `hget`, `getex`, `getdel` and `hgetall` that find
  nothing (`false`, `null` or an empty array) count in
  `php_client_misses_total`. The hit ratio of a cache is
  `1 - misses / operations{status="ok"}` for those commands
  ([PromQL](promql.md#clients)). Inside a phpredis pipeline or `multi` the
  calls return the client, not an answer: no miss is counted there.
- Methods that don't reach the server (options, serializers, `multi` and
  `pipeline` themselves) are not operations; connects are
  [connections](connections.md).
- phpredis reports some server errors (`WRONGTYPE` on a read) as `false`
  without an exception; those count as `ok`, and a read's `false` as a miss.

## RabbitMQ

| `type` | Operations |
|---|---|
| `amqp` | `AMQPExchange::publish`; `AMQPQueue::get`, `ack`, `nack`, `reject`, `consume`; `declare`, `bind`, `unbind`, `purge`, `delete`, `cancel` of either |
| `amqplib` | php-amqplib's channel: `basic_publish`, `batch_basic_publish`, `publish_batch`, `basic_get`, `basic_ack`, `basic_nack`, `basic_reject`, `basic_consume`, each delivery to a consumer, `queue_declare`, `exchange_declare`, `queue_bind`, `queue_unbind`, `queue_purge`, `queue_delete`, `exchange_delete` |

- `resource`: the queue; for a publish, the exchange, or the routing key on
  the default exchange (`""`), where it names the queue.
- **Messages**: a publish counts one message and its body's bytes; a `get`
  that returns a message counts it (one that finds the queue empty is an
  operation without a message: the polls that came back empty are
  `operations{operation="get"} - messages{operation="get"}`).
- **Handling** (`operation="handle"`): what a message costs your code. A
  message taken with `get` is handled from the get's end to its `ack`,
  `nack` or `reject`; a message php-amqplib delivers to a consumer is handled
  for as long as its callback runs, and counts as a message there. Each
  handled message is one `handle` operation.
- **Redeliveries**: a message received with its redelivered flag set: nacked,
  rejected or never acked before. A message that keeps coming back is a
  poison message.
- `amqp`'s `consume()` runs your callback inside it, for as long as it
  consumes: it is counted as an operation without a duration, and the
  messages its callback receives are not seen (their acks are). Symfony
  Messenger's AMQP transport uses `get`, which is covered in full.
- Queue depth and consumer counts are the broker's: RabbitMQ's own
  Prometheus plugin has them.

## Kafka

| `type` | Operations |
|---|---|
| `rdkafka` | `ProducerTopic::produce` and `producev`, the producer's `flush`; `KafkaConsumer::consume`, `ConsumerTopic::consume` and `consumeBatch`, `Queue::consume`; `KafkaConsumer::commit` and `commitAsync` |

- `resource`: the topic. A `consume` that returned a message has its topic;
  one that returned nothing (a timeout, the end of a partition) has
  `resource=""`: the empty polls.
- **Messages**: a produce counts one message and its payload's bytes; a
  consume counts what it returned.
- **flush**: `status="error"` with `error="timeout"` when it returned before
  every message was delivered. A process that exits then loses those
  messages: alert on it.
- **Handling**: a consumer that comes back for its next message has handled
  the last one: `operation="handle"`, from the consume that returned it to
  the next consume.
- `produce` only queues the message in librdkafka, so its time is small;
  delivery happens in the background and at `flush`.
- Consumer lag and rebalances are the broker's and the group's: a Kafka
  exporter has them.

## Errors

`php_client_errors_total` counts every failed operation once, by `error`, a
short list shared by every client so one alert covers them all:

| `error` | |
|---|---|
| `connection` | the connection failed or was lost |
| `timeout` | a timeout, the client's or the server's |
| `deadlock`, `lock_timeout`, `constraint`, `syntax_or_access`, `data`, `resources` | SQL, by [SQLSTATE](#errors-by-sqlstate) |
| `readonly`, `oom`, `wrongtype`, `cluster` | Redis's replies: `READONLY`, `OOM`, `WRONGTYPE`, `MOVED`/`ASK`/`CLUSTERDOWN`/`TRYAGAIN` |
| `not_found`, `access_refused`, `precondition` | RabbitMQ's replies (404, 403, 406); authentication failures of other servers too |
| `queue_full` | librdkafka's local queue is full |
| `other` | anything else |

The kind is read from the exception (its class and message) or the client's
own error; nothing of the message reaches `/metrics`.

## Series and limits

- Every series of these families comes from one slot per shape (type,
  target, operation, resource, caller, `query_id`), in a region of its own,
  `max_queries` (512). Over it, every label is `other`.
- With `function_metrics = top` (the `api` default), only the
  `function_series` shapes with the most time get series of their own; the
  rest are summed with `caller="other"` per type, target, operation and
  resource, so totals stay exact. Such a sum has no last-duration gauge (the
  last value of a group of series is no one's). Errors always keep their
  caller: every failure says where it came from.
- A series appears at its first operation; a status, a miss or a message
  count that has not happened is not written (`zero_series` writes it).

## Library clients

Predis and php-amqplib are PHP code, not extensions: the extension knows
their classes and methods by name (`Predis\Client::__call`,
`PhpAmqpLib\Channel\AMQPChannel::basic_publish`, ...) and reads the few
properties it needs (a connection's host and port, a message's body, tag and
flags) from the objects' own tables, without running any of their code. A
library that renames those classes or properties is simply not seen until
the extension follows it; nothing breaks. Why this is allowed when frameworks
never are: [decision 0002](decisions/0002-client-libraries.md).

## Cost

Measured on a 2-CPU VM, PHP 8.3, `bench/clients.sh` (100,000 operations of
each kind, no server: SQLite in memory, a Predis stand-in):

| configuration | per PDO query | per Predis command |
|---|---:|---:|
| `queries = 0` (the query is still observed as a `db` function) | +620 ns | +15 ns |
| `queries = 1` | +729 ns | +147 ns |
| `type = api` (top 10) | +698 ns | +152 ns |

About 110 to 130 ns per operation, beside a round trip to a server that is
usually 100 times that. The rest of the PDO row is the function's own
observation, as in 1.x. Function calls that are not operations pay nothing.

Memory, per thread, made at its first operation: 4.3 KiB for the operations
in progress, and tables whose pages cost only as they are used: 8 KiB of
slot cache, 10.5 KiB of client objects, 44 KiB of prepared statements (SQL),
14 KiB of messages awaiting their ack (RabbitMQ). 512 bytes of shared memory
per shape.

## Not seen

- MongoDB, Memcached, Elasticsearch's and other HTTP APIs' operations (their
  HTTP calls are in [connections](connections.md#curl)), gRPC, Doctrine DBAL
  or Eloquent above the client (their queries are seen at the client).
- A client whose calls go through code the extension doesn't recognize (a
  fork of a library under another namespace, a C client of another vendor).
