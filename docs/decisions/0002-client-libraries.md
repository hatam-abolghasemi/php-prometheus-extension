# 0002: Name client libraries in the code, never frameworks

Status: accepted. Date: 2026-12-12.

## Context

The one rule ([design 1](../design.md#1-goal-and-the-one-rule)) keeps any
framework, SAPI or process manager out of the code: what differs between them
is a php.ini value, and a framework's preset is documentation.

Client operations ([clients](../clients.md)) need to know what a call means
to read it: which argument is the SQL, which object holds the connection,
whether `false` is a failure or a cache miss, which message an ack settles.
For a client that is an extension (PDO, phpredis, amqp, rdkafka) that
knowledge was already in the code: their functions are PHP's API, like
`curl_exec`. But two of the most used clients are PHP libraries: Predis, the
Redis client of most Laravel apps, and php-amqplib, the RabbitMQ client of
Laravel's queue driver and of many consumers. Left out, the most common PHP
consumers have no queue metrics at all.

## Options

### Name the libraries in the code (chosen)

- A library's operations are a handful of public methods
  (`Predis\Client::__call`, `PhpAmqpLib\Channel\AMQPChannel::basic_publish`,
  ...) and a few properties (a connection's host and port, a message's body,
  tag, flags), read from the objects' own tables: none of the library's code
  runs, and nothing changes in the application.
- Each library is a value of `php_prometheus.clients`, on by default and
  turned off by `clients_disabled`: a team that doesn't want it pays nothing.
- A library that renames a class or a property is not seen until the
  extension follows it. Nothing breaks: its calls are simply not counted.
- What makes a library different from a framework: a client is the boundary
  between the app and a server, the same few calls in every app that uses
  it, and it is what the metrics are about. A framework is how the app's own
  code is organized, different in every app; its knowledge stays in php.ini
  presets.

### A php.ini preset per library (categories)

- `categories = queue:PhpAmqpLib\Channel\AMQPChannel::basic_*` keeps the one
  rule, but gives function series only: no queue name, no message count, no
  handling time, no miss, since a category can't say which argument means
  what.

### Leave libraries out

- The rule stays simple, and half the PHP apps that use RabbitMQ or Redis get
  nothing.

## Decision

Client libraries may be named in the code, in their client's source file
(`pp_redis.c`, `pp_queue.c`), each one a value of `php_prometheus.clients`
that can be turned off. Frameworks, SAPIs and process managers still may not:
the one rule holds for them unchanged.
